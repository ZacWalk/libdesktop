// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows platform abstraction layer. Provides OS-specific implementations for
// file system, threading, networking, and shell integration.

#include "libdesktop/platform.h"
#include "libdesktop/platform/storage.h"

#include "libdesktop/platform/win32.h"
#include "os.h"
#include "../threads_internal.h"
#include "primitives.h"
#include "../agent.h"
#include "../files_internal.h"

#include <psapi.h>
#include <Shlwapi.h>
#include <commdlg.h>
#include <Thumbcache.h>
#include <shobjidl.h>    // SHGetPropertyStoreFromParsingName, etc
#include <propkey.h>     // PKEY_Music_AlbumArtist
#include <propvarutil.h> // InitPropVariantFromString, needs shlwapi.lib
#include <lm.h>
#include <WinIoCtl.h>
#include <SetupAPI.h>
#include <cfgmgr32.h>
#include <Shellapi.h>
#include <mapi.h>
#include <WinInet.h>
#include <wtsapi32.h>
#include <ShlObj.h>
#include <wincodec.h> // WIC: HBITMAP -> surface conversion for shell thumbnails
#include <cstdio>

#pragma comment(lib, "SetupAPI")
#pragma comment(lib, "Cfgmgr32")

#include "libdesktop/core/util.h"
#include "libdesktop/core/strings.h"

#ifdef WINSTORE
#include <roapi.h>
#include <windows.storage.h>
#include <windows.system.h>
#pragma comment(lib, "runtimeobject")
#endif

HINSTANCE get_resource_instance = nullptr;
static HWND s_app_wnd = nullptr;
static void (*s_sync_app_window_enabled)() = nullptr;
static ui_thread_wait s_ui_thread_wait = nullptr;

HWND app_wnd()
{
	return s_app_wnd;
}

void set_app_wnd(const HWND wnd)
{
	s_app_wnd = wnd;
}

void set_app_window_enabled_sync(void (*sync)())
{
	s_sync_app_window_enabled = sync;
}

void platform::sync_app_window_enabled()
{
	if (s_sync_app_window_enabled) s_sync_app_window_enabled();
}

void set_ui_thread_wait(const ui_thread_wait wait)
{
	s_ui_thread_wait = wait;
}

core::blob load_resource(const int id, const LPCWSTR lpType)
{
	core::blob result;
	auto* const hInstance = get_resource_instance;
	auto* const hrsrc = FindResourceW(hInstance, MAKEINTRESOURCE(id), lpType);

	if (hrsrc)
	{
		auto* const hg = LoadResource(hInstance, hrsrc);

		if (hg)
		{
			const auto* const data = static_cast<const uint8_t*>(LockResource(hg));
			result.assign(data, data + SizeofResource(hInstance, hrsrc));
			FreeResource(hg);
		}
	}

	return result;
}

// Values here come from third-party shell property handlers, so an unexpected type or a null
// string must yield an empty value rather than fault or assert.
static std::string string_var(const PROPVARIANT& propVariant)
{
	std::wstring value;
	if (VT_VECTOR & propVariant.vt)
	{
		LPWSTR* strings = nullptr;
		ULONG numStrings = 0;
		if (SUCCEEDED(PropVariantToStringVectorAlloc(propVariant, &strings, &numStrings)))
		{
			for (ULONG index = 0; index < numStrings; index++)
			{
				if (strings[index])
				{
					if (!value.empty())
					{
						value += L", ";
					}
					value += strings[index];
					CoTaskMemFree(strings[index]);
				}
			}
			CoTaskMemFree(strings);
		}
	}
	else if (VT_LPWSTR == propVariant.vt && propVariant.pwszVal)
	{
		value = propVariant.pwszVal;
	}

	return core::utf16_to_utf8(value);
}

// Maximum thumbnail size
static constexpr int max_thumbnail_bytes = 0x1000000;

platform::get_cached_file_properties_response platform::read_shell_properties(const core::file_path path,
                                                                              shell_properties& properties_out)
{
	auto result = get_cached_file_properties_response::fail;

	ComPtr<IShellItem2> item;
	HRESULT hr = SHCreateItemFromParsingName(to_shell_path(path).c_str(), nullptr /*bindContext*/, IID_PPV_ARGS(&item));

	if (SUCCEEDED(hr))
	{
		constexpr GETPROPERTYSTOREFLAGS flags = GPS_DEFAULT;
		ComPtr<IPropertyStore> propStore;
		hr = item->GetPropertyStore(flags, IID_PPV_ARGS(&propStore));

		if (SUCCEEDED(hr))
		{
			result = get_cached_file_properties_response::ok;
			DWORD propCount = 0;
			hr = propStore->GetCount(&propCount);

			// GPS arrives as separate latitude/longitude values plus an N/S/E/W hemisphere ref;
			// collect them here and combine into a coordinate after the loop.
			bool has_gps_lat = false;
			bool has_gps_lon = false;
			double gps_lat = 0.0;
			double gps_lon = 0.0;
			std::wstring gps_lat_ref;
			std::wstring gps_lon_ref;

			if (SUCCEEDED(hr))
			{
				for (DWORD i = 0; i < propCount; i++)
				{
					PROPERTYKEY propKey = {0};
					if (SUCCEEDED(propStore->GetAt(i, &propKey)))
					{
						PROPVARIANT propVar;
						if (SUCCEEDED(propStore->GetValue(propKey, &propVar)))
						{
							if (PKEY_Music_AlbumArtist == propKey)
							{
								properties_out.album_artist = string_var(propVar);
							}
							else if (PKEY_Music_Artist == propKey)
							{
								properties_out.artist = string_var(propVar);
							}
							else if (PKEY_Title == propKey)
							{
								properties_out.title = string_var(propVar);
							}
							else if (PKEY_Music_Genre == propKey)
							{
								properties_out.genre = string_var(propVar);
							}
							else if (PKEY_Music_AlbumTitle == propKey)
							{
								properties_out.album = string_var(propVar);
							}
							else if (PKEY_Comment == propKey)
							{
								properties_out.comment = string_var(propVar);
							}
							else if (PKEY_Media_Year == propKey)
							{
								if (VT_UI4 == propVar.vt)
								{
									properties_out.year = propVar.ulVal;
								}
							}
							else if (PKEY_Music_TrackNumber == propKey)
							{
								if (VT_UI4 == propVar.vt)
								{
									properties_out.track = propVar.ulVal;
								}
							}
							else if (PKEY_Image_HorizontalSize == propKey)
							{
								if (VT_UI4 == propVar.vt)
								{
									properties_out.width = propVar.ulVal;
								}
							}
							else if (PKEY_Image_VerticalSize == propKey)
							{
								if (VT_UI4 == propVar.vt)
								{
									properties_out.height = propVar.ulVal;
								}
							}
							else if (PKEY_Photo_Orientation == propKey)
							{
								if (VT_UI2 == propVar.vt && propVar.uiVal >= 1 && propVar.uiVal <= 8)
								{
									properties_out.orientation = propVar.uiVal;
								}
							}
							else if (PKEY_Photo_DateTaken == propKey)
							{
								// The shell's reading of DateTimeOriginal, delivered as a UTC FILETIME.
								// It is all a cloud placeholder can offer without downloading the file.
								if (VT_FILETIME == propVar.vt)
								{
									properties_out.date_taken = ft_to_ts(propVar.filetime);
								}
							}
							else if (PKEY_Keywords == propKey)
							{
								// Tags/keywords. OneDrive does not expose System.Keywords on placeholders
								// today, but read it for future support / other cloud providers, joined into
								// one space-separated (quoted) tag string.
								LPWSTR* strings = nullptr;
								ULONG numStrings = 0;
								if (SUCCEEDED(PropVariantToStringVectorAlloc(propVar, &strings, &numStrings)))
								{
									std::vector<std::string> keywords;
									keywords.reserve(numStrings);

									for (ULONG s = 0; s < numStrings; ++s)
									{
										keywords.emplace_back(core::utf16_to_utf8(strings[s]));
										CoTaskMemFree(strings[s]);
									}

									CoTaskMemFree(strings);

									properties_out.keywords = std::move(keywords);
								}
							}
							else if (PKEY_GPS_LatitudeDecimal == propKey)
							{
								if (VT_R8 == propVar.vt)
								{
									gps_lat = propVar.dblVal;
									has_gps_lat = true;
								}
							}
							else if (PKEY_GPS_LongitudeDecimal == propKey)
							{
								if (VT_R8 == propVar.vt)
								{
									gps_lon = propVar.dblVal;
									has_gps_lon = true;
								}
							}
							else if (PKEY_GPS_LatitudeRef == propKey)
							{
								if (VT_LPWSTR == propVar.vt && propVar.pwszVal)
								{
									gps_lat_ref = propVar.pwszVal;
								}
							}
							else if (PKEY_GPS_LongitudeRef == propKey)
							{
								if (VT_LPWSTR == propVar.vt && propVar.pwszVal)
								{
									gps_lon_ref = propVar.pwszVal;
								}
							}
							else if (PKEY_ThumbnailStream == propKey || PKEY_Thumbnail == propKey)
							{
								if (VT_STREAM == propVar.vt)
								{
									IStream* stream = propVar.pStream;
									if (nullptr != stream)
									{
										STATSTG stats = {};
										if (SUCCEEDED(stream->Stat(&stats, STATFLAG_NONAME)))
										{
											const auto thumbnail_size = stats.cbSize.QuadPart;

											if (thumbnail_size > 0 && thumbnail_size <= max_thumbnail_bytes)
											{
												core::blob blob;
												blob.resize(static_cast<size_t>(thumbnail_size));
												size_t total_read = 0;

												// Read is allowed to return short without failing, so keep
												// asking until it stops making progress.
												while (total_read < blob.size())
												{
													ULONG bytes_read = 0;

													if (FAILED(
															stream->Read(blob.data() + total_read,
													                     static_cast<ULONG>(blob.size() - total_read),
													                     &bytes_read)) ||
													    bytes_read == 0)
													{
														break;
													}

													total_read += bytes_read;
												}

												// Never decode bytes the stream did not supply.
												if (total_read == blob.size())
												{
													properties_out.thumbnail = std::move(blob);
												}
											}
										}
									}
								}
							}
							PropVariantClear(&propVar);
						}
					}
				}
			}

			// Combine any GPS latitude/longitude read above into a coordinate. The N/S/E/W ref decides
			// the hemisphere; if it is absent we fall back to the sign already on the decimal value.
			if (has_gps_lat && has_gps_lon)
			{
				auto lat = std::abs(gps_lat);
				auto lon = std::abs(gps_lon);
				if (gps_lat_ref.empty()) lat = gps_lat;
				else if (gps_lat_ref == L"S" || gps_lat_ref == L"s") lat = -lat;
				if (gps_lon_ref.empty()) lon = gps_lon;
				else if (gps_lon_ref == L"W" || gps_lon_ref == L"w") lon = -lon;
				properties_out.latitude = lat;
				properties_out.longitude = lon;
			}
		}
	}

	return result;
}

platform::get_cached_file_properties_response platform::get_shell_thumbnail(const core::file_path path,
                                                                            const core::sizei requested_extent,
                                                                            const bool allow_network,
                                                                            bgra_pixels& thumbnail_out)
{
	// Fetch a thumbnail via IShellItemImageFactory -- the same mechanism Windows Explorer uses.
	// For a OneDrive (Files On-Demand) placeholder this returns the cloud provider's thumbnail
	// WITHOUT hydrating (downloading) the full file. Verified empirically that on-disk bytes stay 0.
	// allow_network=false adds SIIGBF_INCACHEONLY (local thumbnail cache only, instant, never hits
	// the network); with allow_network=true a cache miss may fetch the thumbnail from the cloud.
	auto result = get_cached_file_properties_response::fail;

	// SHCreateItemFromParsingName rejects the \\?\ prefix, so this is a shell path even when it is long.
	const auto path_w = to_shell_path(path);

	ComPtr<IShellItemImageFactory> factory;
	auto hr = SHCreateItemFromParsingName(path_w.c_str(), nullptr, IID_PPV_ARGS(&factory));

	if (FAILED(hr))
	{
		return result;
	}

	const auto extent = std::max({requested_extent.cx, requested_extent.cy, 32});
	const SIZE size{extent, extent};

	// NOTE: do NOT use SIIGBF_THUMBNAILONLY here. That flag only returns an already-cached
	// thumbnail and fails (HR 0x8004B205) for a not-yet-cached cloud placeholder, so almost
	// nothing would load. Letting the shell ask the cloud provider's thumbnail handler returns the
	// real thumbnail and -- verified empirically on OneDrive -- does NOT hydrate the file.
	// SIIGBF_INCACHEONLY (when the network is not allowed) keeps it to the instant local cache.
	int flags = SIIGBF_RESIZETOFIT;
	if (!allow_network) flags |= SIIGBF_INCACHEONLY;

	HBITMAP hbitmap = nullptr;
	hr = factory->GetImage(size, flags, &hbitmap);

	const core::scope_exit free_bitmap([&hbitmap]
	{
		if (hbitmap) DeleteObject(hbitmap);
	});

	if (hr == WTS_E_EXTRACTIONPENDING || hr == E_PENDING)
	{
		// Not in the local cache yet (and either network not allowed, or the fetch is in flight).
		return get_cached_file_properties_response::pending;
	}

	if (FAILED(hr) || hbitmap == nullptr)
	{
		return result;
	}

	// Convert the HBITMAP to 32bpp BGRA pixels via WIC; the caller makes its thumbnail from them.
	ComPtr<IWICImagingFactory> wic;
	hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

	ComPtr<IWICBitmap> wic_bitmap;
	if (SUCCEEDED(hr))
	{
		hr = wic->CreateBitmapFromHBITMAP(hbitmap, nullptr, WICBitmapUseAlpha, &wic_bitmap);
	}

	ComPtr<IWICFormatConverter> converter;
	if (SUCCEEDED(hr))
	{
		hr = wic->CreateFormatConverter(&converter);
	}

	if (SUCCEEDED(hr))
	{
		hr = converter->Initialize(wic_bitmap.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
		                           0.0f, WICBitmapPaletteTypeMedianCut);
	}

	uint32_t w = 0;
	uint32_t h = 0;
	if (SUCCEEDED(hr))
	{
		hr = converter->GetSize(&w, &h);
	}

	if (SUCCEEDED(hr) && w > 0 && h > 0)
	{
		bgra_pixels pixels;
		pixels.width = w;
		pixels.height = h;
		const auto stride = static_cast<size_t>(w) * 4u;
		pixels.pixels.resize(stride * h);

		if (SUCCEEDED(converter->CopyPixels(nullptr, static_cast<uint32_t>(stride),
		                                    static_cast<uint32_t>(pixels.pixels.size()), pixels.pixels.data())))
		{
			// Reject the shell's generic file-type icon (returned while OneDrive has not yet
			// produced a cloud thumbnail). A real photo/video thumbnail is fully opaque; the generic
			// icon is drawn on a transparent background. Measuring the fraction of fully transparent
			// pixels cleanly separates them (empirically: thumbnail ~0.00, generic icon ~0.45). When
			// it is only an icon we return 'pending' so the item keeps its own placeholder and can be
			// retried later, once the cloud thumbnail becomes available.
			const auto* const px = pixels.pixels.data();
			size_t transparent = 0;
			size_t sampled = 0;

			for (uint32_t y = 0; y < h; y += 2)
			{
				const auto* const row = px + static_cast<size_t>(y) * stride;

				for (uint32_t x = 0; x < w; x += 2)
				{
					if (row[static_cast<size_t>(x) * 4 + 3] == 0) ++transparent;
					++sampled;
				}
			}

			const auto transparent_fraction = sampled ? static_cast<double>(transparent) / sampled : 1.0;

			if (transparent_fraction > 0.10)
			{
				return get_cached_file_properties_response::pending;
			}

			thumbnail_out = std::move(pixels);
			result = get_cached_file_properties_response::ok;
		}
	}

	return result;
}

bool platform::storage_probe::seek_free(const core::folder_path folder)
{
	if (!folder.is_qualified()) return false;
	const auto path = platform::to_file_system_path(folder);
	if (path.starts_with(L"\\\\?\\UNC\\") || (path.starts_with(L"\\\\") && !path.starts_with(L"\\\\?\\")))
		return false;

	wchar_t mount[MAX_PATH] = {};
	wchar_t volume[MAX_PATH] = {};
	if (!GetVolumePathNameW(path.c_str(), mount, MAX_PATH) || GetDriveTypeW(mount) != DRIVE_FIXED ||
	    !GetVolumeNameForVolumeMountPointW(mount, volume, MAX_PATH))
		return false;

	const auto [at, added] = _volumes.try_emplace(core::utf16_to_utf8(volume), false);
	if (added)
	{
		std::wstring device(volume);
		if (!device.ends_with(L'\\')) return false;
		device.pop_back();
		const auto handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		                                OPEN_EXISTING, 0, nullptr);
		if (handle == INVALID_HANDLE_VALUE) return false;
		const core::scope_exit close([handle] { CloseHandle(handle); });

		STORAGE_PROPERTY_QUERY query{};
		query.PropertyId = StorageDeviceSeekPenaltyProperty;
		query.QueryType = PropertyStandardQuery;
		DEVICE_SEEK_PENALTY_DESCRIPTOR info{};
		DWORD received = 0;
		at->second = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &info, sizeof(info),
		                             &received, nullptr) &&
		             received >= sizeof(info) && info.Size >= sizeof(info) && !info.IncursSeekPenalty;
	}
	return at->second;
}

platform::drives platform::scan_drives()
{
	drives results;
	const auto drives = GetLogicalDrives();

	// Probing a drive with no media raises a system modal ("There is no disk in the drive") unless
	// hard-error reporting is suppressed for this thread.
	DWORD previous_error_mode = 0;
	const auto error_mode_set = SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX,
	                                               &previous_error_mode) != FALSE;
	const core::scope_exit restore_error_mode([error_mode_set, previous_error_mode]
	{
		if (error_mode_set) SetThreadErrorMode(previous_error_mode, nullptr);
	});

	for (int i = 0; i < 26; ++i)
	{
		if (drives & 1 << i)
		{
			wchar_t szDrive[] = L"?:\\";
			szDrive[0] = static_cast<wchar_t>(L'A' + i);

			drive_t d;
			d.name = core::utf16_to_utf8(szDrive);

			switch (::GetDriveType(szDrive))
			{
			case DRIVE_REMOVABLE: d.type = drive_type::removable; break;
			case DRIVE_REMOTE: d.type = drive_type::remote; break;
			case DRIVE_CDROM: d.type = drive_type::cdrom; break;
			default: d.type = drive_type::fixed; break;
			}

			// Volume and size details are unavailable for an empty card reader or optical drive; the
			// drive is still reported so it can be browsed once media is inserted.
			wchar_t szFileSys[MAX_PATH];
			wchar_t szVolNameBuff[MAX_PATH];
			DWORD dwSerial = 0;
			DWORD dwMFL = 0;
			DWORD dwSysFlags = 0;

			if (GetVolumeInformation(szDrive, szVolNameBuff, MAX_PATH, &dwSerial, &dwMFL, &dwSysFlags, szFileSys,
			                         MAX_PATH))
			{
				if (!core::is_empty(szVolNameBuff))
				{
					d.vol_name = core::utf16_to_utf8(szVolNameBuff);
				}

				if (!core::is_empty(szFileSys))
				{
					d.file_system = core::utf16_to_utf8(szFileSys);
				}
			}

			ULARGE_INTEGER free_bytes_available_to_caller, total_number_of_bytes, total_number_of_free_bytes;

			if (GetDiskFreeSpaceEx(szDrive, &free_bytes_available_to_caller, &total_number_of_bytes,
			                       &total_number_of_free_bytes))
			{
				d.used = total_number_of_bytes.QuadPart - total_number_of_free_bytes.QuadPart;
				d.free = free_bytes_available_to_caller.QuadPart;
				d.capacity = total_number_of_bytes.QuadPart;
			}

			results.emplace_back(d);
		}
	}

	return results;
}

static constexpr LCID default_locale = LOCALE_USER_DEFAULT;
std::atomic_bool number_format_invalid = true;
static std::mutex number_format_mutex;

struct number_format_snapshot
{
	std::wstring decimal_sep = L".";
	std::wstring thousand_sep = L",";
	uint32_t leading_zero = 1;
	uint32_t negative_order = 1;

	NUMBERFMTW fmt() const
	{
		NUMBERFMTW result = {};
		result.NumDigits = 0;
		result.LeadingZero = leading_zero;
		result.Grouping = 3;
		result.lpDecimalSep = const_cast<wchar_t*>(decimal_sep.c_str());
		result.lpThousandSep = const_cast<wchar_t*>(thousand_sep.c_str());
		result.NegativeOrder = negative_order;
		return result;
	}
};

static number_format_snapshot number_format;
static std::vector<platform::number_format_probe_snapshot> number_format_probe_snapshots;
static bool number_format_probe_invalidate_during_refresh = false;

static number_format_snapshot read_number_format()
{
	if (!number_format_probe_snapshots.empty())
	{
		const auto probe = number_format_probe_snapshots.front();
		number_format_probe_snapshots.erase(number_format_probe_snapshots.begin());

		if (number_format_probe_invalidate_during_refresh)
		{
			number_format_invalid = true;
			number_format_probe_invalidate_during_refresh = false;
		}

		return {probe.decimal_sep, probe.thousand_sep, probe.leading_zero, probe.negative_order};
	}

	number_format_snapshot result;
	wchar_t decimal_sep[8];
	wchar_t thousand_sep[8];

	// The ANSI variants return code-page bytes that the callers treat as UTF-8; separators
	// such as the French no-break space only survive the round trip through UTF-16.
	if (GetLocaleInfoW(default_locale, LOCALE_SDECIMAL, decimal_sep, std::size(decimal_sep)) == 0)
	{
		wcscpy_s(decimal_sep, L".");
	}

	if (GetLocaleInfoW(default_locale, LOCALE_STHOUSAND, thousand_sep, std::size(thousand_sep)) == 0)
	{
		wcscpy_s(thousand_sep, L",");
	}

	result.decimal_sep = decimal_sep;
	result.thousand_sep = thousand_sep;

	// LOCALE_RETURN_NUMBER writes a DWORD, and cchData counts wchar_t.
	GetLocaleInfoW(default_locale, LOCALE_RETURN_NUMBER | LOCALE_ILZERO, std::bit_cast<LPWSTR>(&result.leading_zero),
	               sizeof(uint32_t) / sizeof(wchar_t));
	GetLocaleInfoW(default_locale, LOCALE_RETURN_NUMBER | LOCALE_INEGNUMBER,
	               std::bit_cast<LPWSTR>(&result.negative_order), sizeof(uint32_t) / sizeof(wchar_t));

	return result;
}

static number_format_snapshot get_number_format()
{
	std::lock_guard lock(number_format_mutex);

	if (number_format_invalid)
	{
		number_format_invalid = false;
		number_format = read_number_format();
	}

	return number_format;
}

std::string platform::format_number(const std::string& num_text)
{
	const auto snapshot = get_number_format();
	auto fmt = snapshot.fmt();

	wchar_t result[64];
	const auto w = core::utf8_to_utf16(num_text);

	if (GetNumberFormatW(default_locale, 0, w.c_str(), &fmt, result, std::size(result)) == 0)
	{
		return num_text;
	}

	return core::utf16_to_utf8(result);
}

std::string platform::number_dec_sep()
{
	const auto snapshot = get_number_format();
	return core::utf16_to_utf8(snapshot.decimal_sep);
}

void platform::set_number_format_probe_snapshots(std::vector<number_format_probe_snapshot> snapshots,
                                                 const bool invalidate_during_refresh)
{
	std::lock_guard lock(number_format_mutex);
	number_format_probe_snapshots = std::move(snapshots);
	number_format_probe_invalidate_during_refresh = invalidate_during_refresh;
	number_format_invalid = true;
}

void platform::clear_number_format_probe_snapshots()
{
	std::lock_guard lock(number_format_mutex);
	number_format_probe_snapshots.clear();
	number_format_probe_invalidate_during_refresh = false;
	number_format_invalid = true;
}

class file_impl final : public platform::file
{
	os::file_ptr _os;
	HANDLE _h = INVALID_HANDLE_VALUE;

	HANDLE native_handle() const
	{
		if (_h != INVALID_HANDLE_VALUE) return _h;
		return reinterpret_cast<HANDLE>(_os ? os::native_file_handle(_os) : 0);
	}

	platform::file_op_result rename_to(const core::file_path& destination, const bool fail_if_exists)
	{
		const auto handle = native_handle();
		if (!handle) return {platform::file_op_result_code::failed, "The file has no native handle.", {}};
		auto target = platform::to_file_system_path(destination);
		// FILE_RENAME_INFO refuses a UNC name that is not in its \\?\UNC\ form, however short.
		if (target.starts_with(L"\\\\") && !target.starts_with(L"\\\\?\\")) target.replace(0, 2, L"\\\\?\\UNC\\");
		const auto bytes = target.size() * sizeof(wchar_t);
		std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + bytes);
		auto* const info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
		info->ReplaceIfExists = fail_if_exists ? FALSE : TRUE;
		info->RootDirectory = nullptr;
		info->FileNameLength = static_cast<DWORD>(bytes);
		std::memcpy(info->FileName, target.data(), bytes);

		if (SetFileInformationByHandle(handle, FileRenameInfo, info, static_cast<DWORD>(buffer.size())) != 0)
			return {platform::file_op_result_code::ok};

		const auto error = GetLastError();
		const auto code = error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS
		                      ? platform::file_op_result_code::already_exists
		                      : platform::file_op_result_code::failed;
		auto message = platform::last_os_error();
		if (message.empty()) message = std::format("Windows error {}", error);
		platform::file_op_result result{code, std::move(message)};
		result.error = {static_cast<int>(error), std::system_category()};
		return result;
	}

	platform::file_op_result remove()
	{
		const auto handle = native_handle();
		if (!handle) return {platform::file_op_result_code::failed, "The file has no native handle.", {}};
		FILE_DISPOSITION_INFO info = {TRUE};
		if (SetFileInformationByHandle(handle, FileDispositionInfo, &info, sizeof(info)) != 0)
			return {platform::file_op_result_code::ok};
		const auto error = GetLastError();
		auto message = platform::last_os_error();
		if (message.empty()) message = "Unable to remove the identity-pinned file.";
		platform::file_op_result result{platform::file_op_result_code::failed, std::move(message)};
		result.error = {static_cast<int>(error), std::system_category()};
		return result;
	}

public:
	file_impl(const HANDLE file) : _h(file) {}

	explicit file_impl(os::file_ptr file) : _os(std::move(file)) {}

	~file_impl() override
	{
		if (_h != INVALID_HANDLE_VALUE)
		{
			CloseHandle(_h);
		}
	}

	uint64_t size() const override
	{
		if (_os) return _os->size();
		LARGE_INTEGER li;
		li.QuadPart = 0;
		if (!GetFileSizeEx(_h, &li))
		{
			return 0;
		}

		return static_cast<uint64_t>(li.QuadPart);
	}

	uint64_t read(uint8_t* buf, const uint64_t buf_size) const override
	{
		if (_os) return _os->read(buf, buf_size);
		uint64_t total_read = 0;
		while (total_read < buf_size)
		{
			const auto chunk_size = static_cast<DWORD>(std::min<uint64_t>(buf_size - total_read, MAXDWORD));
			DWORD chunk_read = 0;

			// A short read is normal at end of file, but a failure is not - callers only see the byte
			// count, so the reason is logged here rather than being reported as a clean truncation.
			if (!ReadFile(_h, buf + total_read, chunk_size, &chunk_read, nullptr))
			{
				core::log(__FUNCTION__, platform::last_os_error());
				break;
			}

			total_read += chunk_read;
			if (chunk_read < chunk_size) break;
		}
		return total_read;
	}

	uint64_t write(const uint8_t* data, const uint64_t size) override
	{
		if (_os) return _os->write(data, size);
		uint64_t total_written = 0;
		while (total_written < size)
		{
			const auto chunk_size = static_cast<DWORD>(std::min<uint64_t>(size - total_written, MAXDWORD));
			DWORD chunk_written = 0;

			if (!WriteFile(_h, data + total_written, chunk_size, &chunk_written, nullptr))
			{
				core::log(__FUNCTION__, platform::last_os_error());
				break;
			}

			total_written += chunk_written;
			if (chunk_written == 0) break;
		}
		return total_written;
	}

	uint64_t read_at(const uint64_t offset, uint8_t* buf, const uint64_t buf_size) const override
	{
		if (_os) return _os->read_at(offset, buf, buf_size);
		const auto old = pos();
		if (old == UINT64_MAX || seek(offset, whence::begin) == UINT64_MAX) return 0;
		const auto result = read(buf, buf_size);
		seek(old, whence::begin);
		return result;
	}

	uint64_t write_at(const uint64_t offset, const uint8_t* data, const uint64_t size) override
	{
		if (_os) return _os->write_at(offset, data, size);
		const auto old = pos();
		if (old == UINT64_MAX || seek(offset, whence::begin) == UINT64_MAX) return 0;
		const auto result = write(data, size);
		seek(old, whence::begin);
		return result;
	}

	bool flush() const override
	{
		if (_os) return _os->flush();
		return FlushFileBuffers(_h) != 0;
	}

	uint64_t seek(const uint64_t pos, const whence w) const override
	{
		if (_os)
		{
			const auto origin = w == whence::begin     ? os::file_whence::begin
			                    : w == whence::current ? os::file_whence::current
			                                           : os::file_whence::end;
			return _os->seek(pos, origin);
		}
		LARGE_INTEGER result = {0, 0};
		LARGE_INTEGER offset;
		offset.QuadPart = pos;

		auto method = FILE_BEGIN;

		switch (w)
		{
		case whence::begin: break;
		case whence::current: method = FILE_CURRENT; break;
		case whence::end: method = FILE_END; break;
		default:;
		}

		if (!SetFilePointerEx(_h, offset, &result, method)) return static_cast<uint64_t>(-1);
		return result.QuadPart;
	}

	uint64_t pos() const override
	{
		if (_os) return _os->position();
		LARGE_INTEGER result = {0, 0};
		constexpr LARGE_INTEGER offset = {0, 0};
		if (!SetFilePointerEx(_h, offset, &result, FILE_CURRENT)) return static_cast<uint64_t>(-1);
		return result.QuadPart;
	}

	bool trunc(const uint64_t pos) const override
	{
		if (_os) return _os->truncate(pos);
		LARGE_INTEGER liOff;
		liOff.QuadPart = pos;
		if (!SetFilePointerEx(_h, liOff, nullptr, FILE_BEGIN)) return false;
		return SetEndOfFile(_h) != 0;
	}

	core::file_path path() const override
	{
		const auto handle = native_handle();
		if (handle && handle != INVALID_HANDLE_VALUE)
		{
			std::vector<wchar_t> path(MAX_PATH);
			auto len = GetFinalPathNameByHandle(handle, path.data(), static_cast<DWORD>(path.size()), VOLUME_NAME_DOS);
			if (len >= path.size())
			{
				path.resize(static_cast<size_t>(len) + 1);
				len = GetFinalPathNameByHandle(handle, path.data(), static_cast<DWORD>(path.size()), VOLUME_NAME_DOS);
			}

			if (len > 0 && len < path.size())
			{
				return core::file_path(core::utf16_to_utf8(std::wstring_view(path.data(), len)));
			}
		}

		return {};
	}

	friend platform::file_op_result platform::move_file(const platform::file_ptr&, core::file_path, bool);
	friend platform::file_op_result platform::delete_file(const platform::file_ptr&);
	friend platform::detail::held_file platform::detail::describe_held(const platform::file_ptr&);
};

platform::file_ptr platform::open_file(const core::file_path path, const file_open_mode mode)
{
	auto os_mode = os::file_open_mode::read;
	auto share = os::file_share_mode::read;
	switch (mode)
	{
	case file_open_mode::read:
		os_mode = os::file_open_mode::read;
		share = os::file_share_mode::read;
		break;
	case file_open_mode::read_shared:
		os_mode = os::file_open_mode::read;
		share = os::file_share_mode::all;
		break;
	case file_open_mode::write:
		os_mode = os::file_open_mode::write;
		share = os::file_share_mode::write;
		break;
	case file_open_mode::read_write:
		os_mode = os::file_open_mode::read_write;
		share = os::file_share_mode::none;
		break;
	case file_open_mode::create:
		os_mode = os::file_open_mode::create;
		share = os::file_share_mode::write;
		break;
	case file_open_mode::create_exclusive:
		os_mode = os::file_open_mode::create;
		share = os::file_share_mode::read;
		break;
	case file_open_mode::create_new:
		os_mode = os::file_open_mode::create_new;
		share = os::file_share_mode::read;
		break;
	case file_open_mode::sequential_scan:
		os_mode = os::file_open_mode::sequential_scan;
		share = os::file_share_mode::read;
		break;
	}

	const auto file = os::open_file(path.pack(), os_mode, share);
	return file ? std::make_shared<file_impl>(file) : nullptr;
}

platform::file_ptr platform::open_file_lock(const core::file_path path, const file_lock_mode mode)
{
	const auto path_w = to_file_system_path(path);
	const auto attributes = GetFileAttributesW(path_w.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return {};
	const bool reading = mode == file_lock_mode::read;
	const auto flags = FILE_FLAG_OPEN_REPARSE_POINT |
	                   ((attributes & FILE_ATTRIBUTE_DIRECTORY) ? FILE_FLAG_BACKUP_SEMANTICS
	                                                            : FILE_FLAG_SEQUENTIAL_SCAN);
	const auto access = reading                                   ? GENERIC_READ
	                    : (attributes & FILE_ATTRIBUTE_DIRECTORY) ? FILE_READ_ATTRIBUTES | DELETE
	                                                              : GENERIC_READ | DELETE;
	const auto share = FILE_SHARE_READ | (reading ? FILE_SHARE_DELETE : 0);
	auto* handle = CreateFileW(path_w.c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return {};
	const core::scope_exit close_on_failure([&handle]
	{
		if (handle != INVALID_HANDLE_VALUE)
		{
			const auto error = GetLastError();
			CloseHandle(handle);
			SetLastError(error);
		}
	});
	if (reading)
	{
		BY_HANDLE_FILE_INFORMATION info{};
		if (!GetFileInformationByHandle(handle, &info)) return {};
		if (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
		{
			SetLastError(ERROR_CANT_ACCESS_FILE);
			return {};
		}
	}
	auto result = std::make_shared<file_impl>(handle);
	handle = INVALID_HANDLE_VALUE;
	return result;
}

platform::file_op_result platform::move_file(const platform::file_ptr& existing, const core::file_path destination,
                                             const bool fail_if_exists)
{
	const auto locked = std::dynamic_pointer_cast<file_impl>(existing);
	if (!locked) return {file_op_result_code::failed, "The file handle is not an identity-pinned Windows token.", {}};
	return locked->rename_to(destination, fail_if_exists);
}

platform::file_op_result platform::delete_file(const platform::file_ptr& existing)
{
	const auto locked = std::dynamic_pointer_cast<file_impl>(existing);
	if (!locked) return {file_op_result_code::failed, "The file handle is not an identity-pinned Windows token.", {}};
	return locked->remove();
}

platform::detail::held_file platform::detail::describe_held(const file_ptr& token)
{
	held_file result;
	const auto* const file = dynamic_cast<const file_impl*>(token.get());
	const auto handle = file ? file->native_handle() : nullptr;
	if (!handle || handle == INVALID_HANDLE_VALUE) return result;

	const auto held = os::query_open_file(reinterpret_cast<uintptr_t>(handle));
	auto& attributes = result.attributes;
	attributes.presence = static_cast<file_presence>(held.presence);
	attributes.is_readonly = held.readonly;
	attributes.is_hidden = held.hidden;
	attributes.is_offline = held.offline;
	attributes.is_reparse = held.reparse;
	attributes.modified = held.modified;
	attributes.created = held.created;
	attributes.size = held.size;
	attributes.identity = {held.identity.volume, held.identity.index, held.identity.valid};
	result.regular = held.exists() && !held.directory && !held.link;
	result.named = held.exists();
	return result;
}

platform::file_ptr platform::make_file_from_handle(const HANDLE h)
{
	if (h == nullptr || h == INVALID_HANDLE_VALUE)
	{
		return {};
	}

	return std::make_shared<file_impl>(h);
}

class mapped_file_impl final : public platform::mapped_file
{
	static DWORD allocation_granularity()
	{
		static const DWORD value = []
		{
			SYSTEM_INFO si{};
			GetSystemInfo(&si);
			return si.dwAllocationGranularity;
		}();

		return value;
	}

	HANDLE _file = INVALID_HANDLE_VALUE;
	HANDLE _section = nullptr;
	const uint8_t* _view = nullptr; // granularity-aligned base of the current view
	size_t _view_size = 0;
	core::cspan _span; // the bytes the caller asked for, inside _view

	uint64_t _file_size = 0;

	void unmap_view()
	{
		if (_view)
		{
			UnmapViewOfFile(_view);
			_view = nullptr;
			_view_size = 0;
			_span = {};
		}
	}

public:
	mapped_file_impl(const HANDLE file, const HANDLE section, const uint64_t file_size) noexcept :
		_file(file), _section(section), _file_size(file_size)
	{
	}

	~mapped_file_impl() override
	{
		unmap_view();
		if (_section) CloseHandle(_section);
		if (_file != INVALID_HANDLE_VALUE) CloseHandle(_file);
	}

	uint64_t file_size() const override { return _file_size; }

	core::cspan data() const override { return _span; }

	core::cspan set_window(const uint64_t offset, const uint64_t len) override
	{
		unmap_view();

		if (offset >= _file_size) return {};

		const auto available = _file_size - offset;
		const auto want = std::min(len, available);
		if (want == 0) return {};

		const uint64_t granularity = allocation_granularity();

		// A view must start on an allocation-granularity boundary, so map from the boundary at or
		// below the requested offset and hand back a span that starts at the offset itself.
		const auto aligned = (offset / granularity) * granularity;
		const auto skew = offset - aligned;
		const auto map_len = skew + want;

		if (map_len > std::numeric_limits<size_t>::max()) return {};

		_view = static_cast<const uint8_t*>(MapViewOfFile(_section, FILE_MAP_READ, static_cast<DWORD>(aligned >> 32),
		                                                  static_cast<DWORD>(aligned & 0xFFFFFFFFull),
		                                                  static_cast<SIZE_T>(map_len)));

		if (!_view)
		{
			core::log(__FUNCTION__, platform::last_os_error());
			return {};
		}

		_view_size = static_cast<size_t>(map_len);
		_span = {_view + skew, static_cast<size_t>(want)};
		return _span;
	}

	void release_working_set() override
	{
		// VirtualUnlock on pages that were never locked removes them from the working set and
		// reports ERROR_NOT_LOCKED. That is the documented way to trim just this mapping rather
		// than the whole process, so the failure is expected and deliberately ignored.
		if (_view) VirtualUnlock(const_cast<uint8_t*>(_view), _view_size);
	}
};

platform::mapped_file_ptr platform::map_file(const core::file_path path, const map_mode mode)
{
	const auto path_w = to_file_system_path(path);
	auto* const file = CreateFileW(path_w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
	                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

	if (file == INVALID_HANDLE_VALUE)
	{
		return {};
	}

	LARGE_INTEGER li{};

	if (!GetFileSizeEx(file, &li) || li.QuadPart <= 0)
	{
		// An empty file cannot be mapped at all, so this is a normal answer rather than a fault.
		CloseHandle(file);
		return {};
	}

	auto* const section = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);

	if (!section)
	{
		core::log(__FUNCTION__, platform::last_os_error());
		CloseHandle(file);
		return {};
	}

	auto result = std::make_shared<mapped_file_impl>(file, section, static_cast<uint64_t>(li.QuadPart));

	if (mode == map_mode::whole_file && result->set_window(0, static_cast<uint64_t>(li.QuadPart)).empty())
	{
		return {};
	}

	return result;
}

platform::file_hash_counters platform::file_hash_perf;

uint32_t platform::file_crc32(const core::file_path path)

{
	return file_crc32(path, {});
}

uint32_t platform::file_crc32(const core::file_path path, const core::cancel_token& token)
{
	return file_crc32_checked(path, token).value_or(0);
}

std::optional<uint32_t> platform::file_crc32_checked(const core::file_path path, const core::cancel_token& token)
{
	bool success = false;
	uint32_t result = core::crc32c_init;
	core::perf_timer timer(file_hash_perf.us, &file_hash_perf.max_us);
	core::bump(file_hash_perf.computed);

	constexpr auto desired_access = GENERIC_READ;
	constexpr auto share_mode = FILE_SHARE_READ;
	constexpr auto creation_disposition = OPEN_EXISTING;
	constexpr auto flags_and_attributes = FILE_FLAG_SEQUENTIAL_SCAN;
	const auto path_w = to_file_system_path(path);
	auto* const hFile = CreateFile(path_w.c_str(), desired_access, share_mode, nullptr, creation_disposition,
	                               flags_and_attributes, nullptr);

	if (INVALID_HANDLE_VALUE != hFile)
	{
		LARGE_INTEGER li;
		li.QuadPart = 0;
		if (!GetFileSizeEx(hFile, &li))
		{
			CloseHandle(hFile);
			core::bump(file_hash_perf.failed);
			return {};
		}

		const auto size = static_cast<uint64_t>(li.QuadPart);
		constexpr uint32_t max_chunk = core::two_fifty_six_k;
		const auto buffer = core::unique_alloc<uint8_t>(max_chunk);

		DWORD dwReadChunk = 0UL;
		uint64_t total_read = 0ULL;

		while (total_read < size && !token.is_cancelled())
		{
			const auto read_size = static_cast<DWORD>(std::min<uint64_t>(max_chunk, size - total_read));
			if (ReadFile(hFile, buffer.get(), read_size, &dwReadChunk, nullptr))
			{
				// A file truncated by another process reads zero bytes without failing; without this the
				// loop would never reach the size taken when the file was opened.
				if (dwReadChunk == 0) break;

				result = core::crc32c(result, buffer.get(), dwReadChunk);
				total_read += dwReadChunk;
			}
			else
			{
				dwReadChunk = 0;
				break;
			}
		}

		success = total_read == size;
		core::bump(file_hash_perf.bytes, total_read);
		CloseHandle(hFile);
	}

	if (!success) core::bump(file_hash_perf.failed);

	return success ? std::optional{~result} : std::nullopt;
}

// GUID_DEVINTERFACE_DISK. Defined here because the SDK only declares it and which import library
// supplies the symbol varies between SDK versions.
static constexpr GUID guid_devinterface_disk = {0x53f56307,
                                                0xb6bf,
                                                0x11d0,
                                                {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};

static bool volume_device_number(const HANDLE device, STORAGE_DEVICE_NUMBER& result)
{
	DWORD returned = 0;
	return DeviceIoControl(device, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &result, sizeof(result), &returned,
	                       nullptr) != 0;
}

// Finds the device node of the disk a volume lives on, matched by storage device number because
// that is the only identifier both the volume and the disk interface report.
static bool find_disk_devinst(const STORAGE_DEVICE_NUMBER& volume_device, DEVINST& result)
{
	auto* const devices = SetupDiGetClassDevs(&guid_devinterface_disk, nullptr, nullptr,
	                                          DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);

	if (devices == INVALID_HANDLE_VALUE)
	{
		core::log(__FUNCTION__, std::format("SetupDiGetClassDevs: {}", platform::last_os_error()));
		return false;
	}

	const core::scope_exit close_devices([devices] { SetupDiDestroyDeviceInfoList(devices); });

	SP_DEVICE_INTERFACE_DATA interface_data = {sizeof(interface_data)};

	for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devices, nullptr, &guid_devinterface_disk, i, &interface_data); ++i)
	{
		// Inline path storage keeps the detail buffer correctly aligned; a device path that does not
		// fit simply fails the call and is skipped.
		struct
		{
			SP_DEVICE_INTERFACE_DETAIL_DATA detail;
			wchar_t path[MAX_PATH];
		} storage = {};

		storage.detail.cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA);

		SP_DEVINFO_DATA info_data = {sizeof(info_data)};

		if (!SetupDiGetDeviceInterfaceDetail(devices, &interface_data, &storage.detail, sizeof(storage), nullptr,
		                                     &info_data))
		{
			continue;
		}

		auto* const disk = CreateFile(storage.detail.DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		                              OPEN_EXISTING, 0, nullptr);

		if (disk == INVALID_HANDLE_VALUE)
		{
			continue;
		}

		STORAGE_DEVICE_NUMBER disk_device = {};
		const auto matched = volume_device_number(disk, disk_device) &&
		                     disk_device.DeviceType == volume_device.DeviceType &&
		                     disk_device.DeviceNumber == volume_device.DeviceNumber;

		CloseHandle(disk);

		if (matched)
		{
			result = info_data.DevInst;
			return true;
		}
	}

	return false;
}

// Removing a USB drive is a PnP operation on the device node the volume sits on. The storage
// eject IOCTL only ejects media from a drive that has removable media, so it fails for the USB
// disks and external drives this command exists to remove.
static bool request_device_eject(const wchar_t drive_letter)
{
	const std::wstring volume_path = std::wstring(L"\\\\.\\") + drive_letter + L':';

	// Query access only: the device cannot be removed while a handle asks for more than that.
	auto* const volume = CreateFile(volume_path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
	                                0, nullptr);

	if (volume == INVALID_HANDLE_VALUE)
	{
		core::log(__FUNCTION__, std::format("CreateFile: {}", platform::last_os_error()));
		return false;
	}

	STORAGE_DEVICE_NUMBER volume_device = {};
	const auto have_device = volume_device_number(volume, volume_device);
	const std::string device_number_error = have_device ? std::string{} : platform::last_os_error();
	CloseHandle(volume);

	if (!have_device)
	{
		core::log(__FUNCTION__, std::format("IOCTL_STORAGE_GET_DEVICE_NUMBER: {}", device_number_error));
		return false;
	}

	DEVINST disk_devinst = 0;

	if (!find_disk_devinst(volume_device, disk_devinst))
	{
		core::log(__FUNCTION__, std::format("no disk device for {}:", core::utf16_to_utf8({&drive_letter, 1})));
		return false;
	}

	// The disk node itself is not removable; the parent is the device that can be unplugged.
	DEVINST parent_devinst = 0;

	if (CM_Get_Parent(&parent_devinst, disk_devinst, 0) != CR_SUCCESS)
	{
		core::log(__FUNCTION__, "CM_Get_Parent failed");
		return false;
	}

	constexpr auto attempts = 3;

	for (auto attempt = 0; attempt < attempts; ++attempt)
	{
		auto veto_type = PNP_VetoTypeUnknown;
		wchar_t veto_name[MAX_PATH] = {};

		if (CM_Request_Device_Eject(parent_devinst, &veto_type, veto_name, MAX_PATH, 0) == CR_SUCCESS)
		{
			return true;
		}

		if (attempt + 1 == attempts)
		{
			core::log(__FUNCTION__, std::format("CM_Request_Device_Eject vetoed by {} ({})",
			                                    core::utf16_to_utf8(veto_name), static_cast<int>(veto_type)));
		}
		else
		{
			// A veto is usually a handle that is about to close, so give it a moment.
			Sleep(200 * (attempt + 1));
		}
	}

	return false;
}

bool platform::can_eject()
{
	return true;
}

// Ejects the volume at path. Runs on a worker: it locks, dismounts and waits on the device.
bool platform::eject(const core::folder_path path)
{
	// The device path is built from the drive letter and colon, so anything else is not a volume.
	const auto text = path.text();

	if (text.size() < 2 || !std::isalpha(static_cast<unsigned char>(text[0])) || text[1] != ':')
	{
		return false;
	}

	const auto drive_letter = static_cast<wchar_t>(text[0]);
	const std::wstring vol_w = std::wstring(L"\\\\.\\") + drive_letter + L':';

	constexpr auto share_mode = FILE_SHARE_READ | FILE_SHARE_WRITE;
	constexpr auto access_mode = GENERIC_READ | GENERIC_WRITE;

	auto* const device = CreateFile(vol_w.c_str(), access_mode, share_mode, nullptr, OPEN_EXISTING, 0, nullptr);

	if (device == INVALID_HANDLE_VALUE)
	{
		core::log(__FUNCTION__, std::format("CreateFile {}: {}", core::utf16_to_utf8(vol_w), last_os_error()));
		return false;
	}

	auto media_ejected = false;
	auto locked = false;

	{
		const core::scope_exit close_device([device] { CloseHandle(device); });

		DWORD returned = 0;
		constexpr auto lock_attempts = 5;

		// Locking is what makes the dismount safe: it fails while another handle is open instead of
		// tearing a volume away from whoever is writing to it. Retries cover a handle mid-close.
		for (auto attempt = 0; attempt < lock_attempts && !locked; ++attempt)
		{
			locked = DeviceIoControl(device, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &returned, nullptr) != 0;

			if (!locked)
			{
				if (attempt + 1 == lock_attempts)
				{
					core::log(__FUNCTION__, std::format("FSCTL_LOCK_VOLUME: {}", last_os_error()));
				}
				else
				{
					Sleep(100 * (attempt + 1));
				}
			}
		}

		if (locked)
		{
			if (DeviceIoControl(device, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &returned, nullptr))
			{
				PREVENT_MEDIA_REMOVAL allow_removal = {};
				allow_removal.PreventMediaRemoval = FALSE;

				// Drives without removable media reject this; that is not a failure to eject.
				if (!DeviceIoControl(device, IOCTL_STORAGE_MEDIA_REMOVAL, &allow_removal, sizeof(allow_removal),
				                     nullptr, 0, &returned, nullptr))
				{
					core::log(__FUNCTION__, std::format("IOCTL_STORAGE_MEDIA_REMOVAL: {}", last_os_error()));
				}

				media_ejected = DeviceIoControl(device, IOCTL_STORAGE_EJECT_MEDIA, nullptr, 0, nullptr, 0, &returned,
				                                nullptr) != 0;

				if (!media_ejected)
				{
					core::log(__FUNCTION__, std::format("IOCTL_STORAGE_EJECT_MEDIA: {}", last_os_error()));
				}
			}
			else
			{
				core::log(__FUNCTION__, std::format("FSCTL_DISMOUNT_VOLUME: {}", last_os_error()));
			}
		}
	}

	// Media eject covers optical drives and card readers. Everything else - including a volume that
	// could not be locked - is removed through its device node, which lets the system flush and
	// dismount in order and report what is holding the drive instead of forcing it away.
	return media_ejected || request_device_eject(drive_letter);
}

core::file_path platform::running_app_path()
{
	// The buffer is grown until the name fits; GetModuleFileName truncates without failing on
	// Windows Vista and later, so a full buffer is treated as truncation.
	std::wstring result(MAX_PATH, 0);

	for (;;)
	{
		const auto len = GetModuleFileName(get_resource_instance, result.data(), static_cast<DWORD>(result.size()));

		if (len == 0)
		{
			core::log(__FUNCTION__, last_os_error());
			return {};
		}

		if (len < result.size())
		{
			result.resize(len);
			return core::file_path(core::utf16_to_utf8(result));
		}

		if (result.size() >= 32768) return {};
		result.resize(result.size() * 2);
	}
}

static void add_library_paths(REFIID libraryId, core::unique_folders& results)
{
	ComPtr<IShellLibrary> plib;
	const auto hr = CoCreateInstance(CLSID_ShellLibrary, nullptr, CLSCTX_ALL, IID_PPV_ARGS(plib.GetAddressOf()));

	if (SUCCEEDED(hr))
	{
		if (plib && SUCCEEDED(plib->LoadLibraryFromKnownFolder(libraryId, STGM_READ)))
		{
			ComPtr<IShellItemArray> pFolders;

			if (SUCCEEDED(plib->GetFolders(LFF_FORCEFILESYSTEM, IID_PPV_ARGS(&pFolders))))
			{
				ComPtr<IEnumShellItems> spEnum;

				if (SUCCEEDED(pFolders->EnumItems(&spEnum)))
				{
					for (ComPtr<IShellItem> spPrinter; spEnum->Next(1, &spPrinter, nullptr) == S_OK; spPrinter.Reset())
					{
						wchar_t* spszName = nullptr;

						if (SUCCEEDED(spPrinter->GetDisplayName(SIGDN_FILESYSPATH, &spszName)))
						{
							results.emplace(core::folder_path(core::utf16_to_utf8(spszName)));
							CoTaskMemFree(spszName);
						}
					}
				}
			}
		}
	}
}

static core::folder_path path_of(const os::known_folder folder, const bool create = false)
{
	return core::folder_path(os::known_folder_path(folder, create));
}

static core::folder_path app_data()
{
	const auto folder = path_of(os::known_folder::local_app_data, true).combine(core::app_name());
	platform::create_folder(folder);
	return folder;
}

static core::folder_path app_cache_data()
{
	// Existing users already have cache data at %LOCALAPPDATA%\<application>; this stays the
	// location for desktop builds and the fallback when the Store lookup below fails.
	const auto default_folder = path_of(os::known_folder::local_app_data, true).combine(core::app_name());

#ifdef WINSTORE
	// Store packages are expected to keep their index in the package LocalCache folder.
	core::folder_path result;

	ComPtr<ABI::Windows::Storage::IApplicationDataStatics> app_data_statics;
	HRESULT hr = RoGetActivationFactory(
		Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_Storage_ApplicationData).Get(),
		IID_PPV_ARGS(&app_data_statics));

	if (SUCCEEDED(hr))
	{
		ComPtr<ABI::Windows::Storage::IApplicationData> app_data;
		hr = app_data_statics->get_Current(&app_data);

		if (SUCCEEDED(hr))
		{
			ComPtr<ABI::Windows::Storage::IApplicationData2> app_data2;
			hr = app_data.As(&app_data2);

			if (SUCCEEDED(hr))
			{
				ComPtr<ABI::Windows::Storage::IStorageFolder> cache_folder;
				hr = app_data2->get_LocalCacheFolder(&cache_folder);

				if (SUCCEEDED(hr))
				{
					ComPtr<ABI::Windows::Storage::IStorageItem> storage_item;
					hr = cache_folder.As(&storage_item);

					if (SUCCEEDED(hr))
					{
						HSTRING path_hstring = nullptr;
						hr = storage_item->get_Path(&path_hstring);

						if (SUCCEEDED(hr) && path_hstring)
						{
							UINT32 path_length = 0;
							const wchar_t* path_buffer = WindowsGetStringRawBuffer(path_hstring, &path_length);
							if (path_buffer && path_length > 0)
							{
								result = to_folder_path(std::wstring_view(path_buffer, path_length));
							}
							WindowsDeleteString(path_hstring);
						}
					}
				}
			}
		}
	}

	if (result.is_empty())
	{
		core::log(__FUNCTION__, "LocalCacheFolder unavailable; using local app data");
	}
	else
	{
		return result;
	}
#endif

	platform::create_folder(default_folder);
	return default_folder;
}

static core::folder_path shell_known_folder(REFIID id)
{
	core::folder_path result;
	PWSTR path;

	if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) && path)
	{
		result = core::folder_path(core::utf16_to_utf8(path));
		CoTaskMemFree(path);
	}

	return result;
}

static core::folder_path dropbox(const std::string_view sub_folder)
{
	const auto dropbox = path_of(os::known_folder::profile).combine("Dropbox");
	if (platform::exists(dropbox)) return dropbox;

	const auto info_path = path_of(os::known_folder::local_app_data).combine("Dropbox").combine_file("info.json");

	if (platform::exists(info_path))
	{
		const auto info = platform::json_from_file(info_path);

		const core::folder_path personal_path(
			core::json::safe_string(core::json::safe_object(info, "personal"), "path"));
		if (platform::exists(personal_path))
		{
			const auto result = personal_path.combine(sub_folder);

			if (platform::exists(result))
			{
				return result;
			}
		}

		const core::folder_path business_path(
			core::json::safe_string(core::json::safe_object(info, "business"), "path"));

		if (platform::exists(business_path))
		{
			const auto result = business_path.combine(sub_folder);

			if (platform::exists(result))
			{
				return result;
			}
		}
	}

	return dropbox;
}

static core::folder_path onedrive_root_folder()
{
	core::folder_path result;

	HKEY hKey;
	wchar_t path[MAX_PATH] = {0};
	DWORD dwLen = sizeof(path) - sizeof(wchar_t); // leave room for a terminator the value may omit
	DWORD dwType = 0;

	if (ERROR_SUCCESS == RegOpenKeyEx(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\OneDrive", 0, KEY_QUERY_VALUE, &hKey))
	{
		if (ERROR_SUCCESS ==
		        RegQueryValueEx(hKey, L"UserFolder", nullptr, &dwType, std::bit_cast<LPBYTE>(&path[0]), &dwLen) &&
		    dwType == REG_SZ)
		{
			result = core::folder_path(core::utf16_to_utf8(path));
		}

		RegCloseKey(hKey);
	}

	// The key exists before the value does on a fresh install, so the profile fallback covers both.
	if (result.is_empty())
	{
		result = path_of(os::known_folder::profile).combine("OneDrive");
	}

	return result;
}

static core::folder_path onedrive(const std::string_view sub_folder, const std::string_view sub_folder2 = {})
{
	const auto root = onedrive_root_folder();

	if (platform::exists(root))
	{
		auto result = root.combine(sub_folder);

		if (!sub_folder2.empty())
		{
			result = result.combine(sub_folder2);
		}

		if (platform::exists(result))
		{
			return result;
		}
	}

	return {};
}

core::folder_path platform::known_path(const known_folder f)
{
	switch (f)
	{
	case known_folder::running_app_folder: return running_app_path().folder();
	case known_folder::test_files_folder: return running_app_path().folder().combine("test");
	case known_folder::app_data: return app_data();
	case known_folder::roaming_app_data: return path_of(os::known_folder::roaming_app_data);
	case known_folder::app_cache_data: return app_cache_data();
	case known_folder::downloads: return shell_known_folder(FOLDERID_Downloads);
	case known_folder::pictures: return path_of(os::known_folder::pictures);
	case known_folder::video: return path_of(os::known_folder::videos);
	case known_folder::music: return path_of(os::known_folder::music);
	case known_folder::documents: return path_of(os::known_folder::documents);
	case known_folder::desktop: return path_of(os::known_folder::desktop);
	case known_folder::dropbox_photos: return dropbox("photos");
	case known_folder::onedrive_pictures: return onedrive("pictures");
	case known_folder::onedrive_video: return onedrive("video");
	case known_folder::onedrive_music: return onedrive("music");
	case known_folder::onedrive_camera_roll: return onedrive("pictures", "Camera Roll");
	case known_folder::home: return path_of(os::known_folder::profile);
	default:;
	}

	return {};
}

core::unique_folders platform::known_folders()
{
	core::unique_folders result;

	result.emplace(known_path(known_folder::pictures));
	result.emplace(path_of(os::known_folder::public_pictures));
	add_library_paths(FOLDERID_PicturesLibrary, result);
	result.emplace(known_path(known_folder::video));

	result.emplace(path_of(os::known_folder::public_videos));
	add_library_paths(FOLDERID_VideosLibrary, result);

	result.emplace(known_path(known_folder::music));
	result.emplace(path_of(os::known_folder::public_music));
	add_library_paths(FOLDERID_MusicLibrary, result);

	result.emplace(known_path(known_folder::documents));
	result.emplace(path_of(os::known_folder::public_documents));
	add_library_paths(FOLDERID_DocumentsLibrary, result);

	result.emplace(known_path(known_folder::desktop));

	const auto folder = known_path(known_folder::downloads);
	if (!folder.is_empty()) result.emplace(folder);

	if (platform::exists(known_path(known_folder::dropbox_photos)))
		result.emplace(known_path(known_folder::dropbox_photos));
	if (platform::exists(known_path(known_folder::onedrive_pictures)))
		result.emplace(known_path(known_folder::onedrive_pictures));
	if (platform::exists(known_path(known_folder::onedrive_video)))
		result.emplace(known_path(known_folder::onedrive_video));
	if (platform::exists(known_path(known_folder::onedrive_music)))
		result.emplace(known_path(known_folder::onedrive_music));

	const auto drives = scan_drives();

	for (const auto& d : drives)
	{
		result.emplace(core::folder_path(d.name));
	}

	return result;
}

platform::local_folders_result platform::local_folders()
{
	local_folders_result result;

	result.pictures = known_path(known_folder::pictures);

	result.video = known_path(known_folder::video);

	result.music = known_path(known_folder::music);

	result.desktop = known_path(known_folder::desktop);

	const auto downloads = known_path(known_folder::downloads);

	if (!downloads.is_empty())
	{
		result.downloads = downloads;
	}

	const auto dropbox = known_path(known_folder::dropbox_photos);

	if (platform::exists(dropbox))
	{
		result.dropbox_photos = dropbox;
	}

	const auto onedrive_pictures = known_path(known_folder::onedrive_pictures);

	if (platform::exists(onedrive_pictures))
	{
		result.onedrive_pictures = onedrive_pictures;
	}

	const auto onedrive_video = known_path(known_folder::onedrive_video);

	if (platform::exists(onedrive_video))
	{
		result.onedrive_video = onedrive_video;
	}

	const auto onedrive_music = known_path(known_folder::onedrive_music);

	if (platform::exists(onedrive_music))
	{
		result.onedrive_music = onedrive_music;
	}

	return result;
}

std::string platform::user_language()
{
	wchar_t language[16]{};
	wchar_t country[16]{};

	// Both calls return 0 on failure, otherwise the character count including the terminating null.
	const auto language_len = GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_SISO639LANGNAME, language, std::size(language));

	if (language_len < 2) return {};

	std::wstring result(language, static_cast<size_t>(language_len) - 1);

	const auto country_len = GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, country, std::size(country));

	if (country_len >= 2)
	{
		result += L'_';
		result.append(country, static_cast<size_t>(country_len) - 1);
	}

	return core::utf16_to_utf8(result);
}

platform::mail_result platform::classify_mapi_result(const uint32_t result_code)
{
	if (result_code == SUCCESS_SUCCESS) return mail_result::sent;
	if (result_code == MAPI_USER_ABORT) return mail_result::canceled;
	return mail_result::failed;
}

bool platform::can_send_mail()
{
	return true;
}

platform::mail_result platform::send_mail(const std::string_view to, const std::string_view subject,
                                          const std::string_view text, const attachments_t& attachments)
{
	core::assert_true(platform::is_ui_thread());

	auto* hwndParent = app_wnd();

	// some extra precautions are required to use MAPISendMail as it
	// tends to enable the parent window in between dialogs (after
	// the login dialog, but before the send note dialog).
	SetCapture(hwndParent);
	SetFocus(nullptr);

	HINSTANCE handle = LoadLibraryExA("MAPI32.DLL", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	auto result = mail_result::failed;

	if (handle)
	{
		auto mapi_send_mail = std::bit_cast<LPMAPISENDMAIL>(GetProcAddress(handle, "MAPISendMail"));
		auto mapi_send_mail_w = std::bit_cast<LPMAPISENDMAILW>(GetProcAddress(handle, "MAPISendMailW"));

		if (mapi_send_mail_w)
		{
			auto to_w = core::utf8_to_utf16(to);
			auto subject_w = core::utf8_to_utf16(subject);
			auto text_w = core::utf8_to_utf16(text);

			MapiRecipDescW recipients = {};
			recipients.ulRecipClass = MAPI_TO;
			recipients.lpszAddress = const_cast<LPWSTR>(to_w.c_str());
			recipients.lpszName = recipients.lpszAddress;

			MapiMessageW message_w = {};

			std::vector<MapiFileDescW> files;
			std::vector<std::pair<std::wstring, std::wstring>> attachments_w;

			for (const auto& a : attachments)
			{
				attachments_w.emplace_back(core::utf8_to_utf16(a.first), core::utf8_to_utf16(a.second.str()));
			}

			for (const auto& a : attachments_w)
			{
				MapiFileDescW fd = {};

				fd.lpszPathName = const_cast<wchar_t*>(a.second.c_str());
				fd.lpszFileName = const_cast<wchar_t*>(a.first.c_str());
				fd.nPosition = static_cast<ULONG>(-1);

				files.emplace_back(fd);
			}

			if (!files.empty())
			{
				message_w.nFileCount = static_cast<uint32_t>(files.size());
				message_w.lpFiles = files.data();
			}

			if (!to_w.empty())
			{
				message_w.lpRecips = &recipients;
				message_w.nRecipCount = 1;
			}

			message_w.lpszSubject = const_cast<LPWSTR>(subject_w.c_str());
			message_w.lpszNoteText = const_cast<LPWSTR>(text_w.c_str());

			const auto result_code = mapi_send_mail_w(0, std::bit_cast<ULONG_PTR>(hwndParent), &message_w,
			                                     MAPI_LOGON_UI | MAPI_DIALOG, 0);
			result = classify_mapi_result(result_code);
		}
		else if (mapi_send_mail)
		{
			auto to_s = std::string(to);
			auto subject_s = std::string(subject);
			auto text_s = std::string(text);

			MapiRecipDesc recipients = {};
			recipients.ulRecipClass = MAPI_TO;
			recipients.lpszAddress = const_cast<LPSTR>(std::bit_cast<const char*>(to_s.c_str()));
			recipients.lpszName = recipients.lpszAddress;

			MapiMessage message_a = {};

			std::vector<MapiFileDesc> files;
			std::vector<std::pair<std::string, std::string>> attachments_a;

			for (const auto& a : attachments)
			{
				attachments_a.emplace_back(a.first, a.second.str());
			}

			for (const auto& a : attachments_a)
			{
				MapiFileDesc fd = {};

				fd.nPosition = 0xFFFFFFFF;
				fd.lpszPathName = const_cast<char*>(std::bit_cast<const char*>(a.second.c_str()));
				fd.lpszFileName = const_cast<char*>(std::bit_cast<const char*>(a.first.c_str()));

				files.emplace_back(fd);
			}

			if (!files.empty())
			{
				message_a.nFileCount = static_cast<uint32_t>(files.size());
				message_a.lpFiles = files.data();
			}

			if (!to.empty())
			{
				message_a.lpRecips = &recipients;
				message_a.nRecipCount = 1;
			}

			message_a.lpszSubject = const_cast<LPSTR>(std::bit_cast<const char*>(subject_s.c_str()));
			message_a.lpszNoteText = const_cast<LPSTR>(std::bit_cast<const char*>(text_s.c_str()));

			const auto result_code = mapi_send_mail(0, std::bit_cast<ULONG_PTR>(hwndParent), &message_a,
			                                   MAPI_LOGON_UI | MAPI_DIALOG, 0);
			result = classify_mapi_result(result_code);
		}

		FreeLibrary(handle);
	}

	// after returning from the MAPISendMail call, the window must
	// have its logical enabled state restored and focus returned to the frame.
	ReleaseCapture();

	sync_app_window_enabled();
	SetActiveWindow(nullptr);
	SetActiveWindow(hwndParent);
	SetFocus(hwndParent);

	return result;
}

std::chrono::milliseconds platform::caret_blink_time()
{
	const auto milliseconds = GetCaretBlinkTime();
	return std::chrono::milliseconds{milliseconds == INFINITE ? 0 : milliseconds};
}

uint32_t platform::process_id()
{
	return GetCurrentProcessId();
}

static HANDLE g_startup_scope = nullptr;

bool platform::claim_startup_scope()
{
	if (g_startup_scope) return true;

	// Names the window between this process starting and its first idle frame, per user session. Only
	// one process holds it at a time, so overlapping launches can tell themselves apart from a repeat
	// of a launch that failed. A crash releases it with the process, which is the case that matters.
	const auto scope_name = L"Local\\"s + core::utf8_to_utf16(core::app_name()) + L"StartupScope"s;
	g_startup_scope = ::CreateMutexW(nullptr, TRUE, scope_name.c_str());

	if (!g_startup_scope) return false;

	if (::GetLastError() == ERROR_ALREADY_EXISTS)
	{
		::CloseHandle(g_startup_scope);
		g_startup_scope = nullptr;
		return false;
	}

	return true;
}

void platform::release_startup_scope()
{
	if (g_startup_scope)
	{
		::ReleaseMutex(g_startup_scope);
		::CloseHandle(g_startup_scope);
		g_startup_scope = nullptr;
	}
}

platform::thread_init::thread_init() : thread_init(thread_purpose::shell)
{
}

platform::thread_init::thread_init(const thread_purpose purpose) : _purpose(purpose)
{
	// https://support.microsoft.com/en-us/help/287087/info-calling-shell-functions-and-interfaces-from-a-multithreaded-apart
	switch (purpose)
	{
	case thread_purpose::shell: _hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); break;
	case thread_purpose::worker: _hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); break;
	case thread_purpose::windows: _hr = OleInitialize(nullptr); break;
	}
}

platform::thread_init::~thread_init()
{
	if (FAILED(_hr)) return;
	if (_purpose == thread_purpose::windows) OleUninitialize();
	else CoUninitialize();
}

bool platform::thread_init::ready() const
{
	return SUCCEEDED(_hr);
}

std::optional<std::string> platform::environment_variable(const std::string_view name)
{
	if (name.empty() || name.find_first_of(std::string_view("=\0", 2)) != std::string_view::npos) return std::nullopt;
	const auto wide = core::utf8_to_utf16(name);
	std::wstring value(64, L'\0');
	// Again where the value grew between asking its size and reading it.
	for (auto attempt = 0; attempt < 3; ++attempt)
	{
		SetLastError(ERROR_SUCCESS);
		const auto length = GetEnvironmentVariableW(wide.c_str(), value.data(), static_cast<DWORD>(value.size()));
		if (length == 0) return GetLastError() == ERROR_ENVVAR_NOT_FOUND ? std::nullopt : std::optional<std::string>("");
		if (length < value.size())
		{
			value.resize(length);
			return core::utf16_to_utf8(value);
		}
		value.resize(length);
	}
	return std::nullopt;
}

std::vector<std::string> platform::command_line_arguments()
{
	std::vector<std::string> result;
	int count = 0;
	auto* const arguments = CommandLineToArgvW(GetCommandLineW(), &count);
	if (!arguments) return result;
	result.reserve(static_cast<size_t>(count));
	for (auto i = 0; i < count; ++i) result.push_back(core::utf16_to_utf8(arguments[i]));
	LocalFree(arguments);
	return result;
}

// The session's state says a lock; the input desktop says a lock the state has not caught up with yet, or a secure
// prompt over the desktop: one this session cannot open, or one other than its own.
bool platform::is_screen_locked()
{
	LPWSTR buffer = nullptr;
	DWORD bytes = 0;
	if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, &buffer,
	                                &bytes) &&
	    buffer)
	{
		const auto* const info = reinterpret_cast<const WTSINFOEXW*>(buffer);
		// Windows 7 numbers the two states the other way round.
		const auto lock_state = windows_release() == os_release::windows_7 ? WTS_SESSIONSTATE_UNLOCK
		                                                                    : WTS_SESSIONSTATE_LOCK;
		const auto locked = info->Level == 1 && info->Data.WTSInfoExLevel1.SessionFlags == lock_state;
		WTSFreeMemory(buffer);
		if (locked) return true;
	}

	const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
	if (!desktop) return true;
	wchar_t name[32]{};
	DWORD needed = 0;
	const auto named = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed) != FALSE;
	CloseDesktop(desktop);
	return named && _wcsicmp(name, L"Default") != 0;
}

platform::media_thread_priority::media_thread_priority()
{
	// Join the MMCSS "Pro Audio" class so the OS scheduler keeps this audio thread
	// running promptly even while the video-decode thread is busy. Failure is
	// non-fatal (the thread simply runs at normal priority).
	_task = os::join_pro_audio_class();
}

platform::media_thread_priority::~media_thread_priority()
{
	os::leave_pro_audio_class(_task);
	_task = nullptr;
}

namespace
{
	constexpr uint64_t ticks_per_ms = 10'000;
	constexpr uint64_t ticks_per_week = 7ull * 24 * 60 * 60 * 1000 * ticks_per_ms;

	thread_local uint64_t time_zone_queries = 0;

	std::optional<uint64_t> add_offset(const uint64_t ts, const int64_t offset)
	{
		const auto magnitude = offset < 0 ? 0ull - static_cast<uint64_t>(offset) : static_cast<uint64_t>(offset);
		if (offset < 0 ? ts < magnitude : ts > UINT64_MAX - magnitude) return {};
		return offset < 0 ? ts - magnitude : ts + magnitude;
	}

	// SYSTEMTIME carries milliseconds, so the offset is taken at the millisecond and the finer
	// FILETIME fraction is carried across unchanged.
	std::optional<int64_t> system_offset(const uint64_t ts, const TIME_ZONE_INFORMATION& rules, const bool to_local)
	{
		++time_zone_queries;
		const auto ft = ts_to_ft(ts - ts % ticks_per_ms);
		SYSTEMTIME source = {};
		SYSTEMTIME converted = {};
		FILETIME result = {};

		if (!FileTimeToSystemTime(&ft, &source) ||
		    !(to_local ? SystemTimeToTzSpecificLocalTime(&rules, &source, &converted)
		               : TzSpecificLocalTimeToSystemTime(&rules, &source, &converted)) ||
		    !SystemTimeToFileTime(&converted, &result))
		{
			return {};
		}

		return static_cast<int64_t>(ft_to_ts(result)) - static_cast<int64_t>(ft_to_ts(ft));
	}

	// The offsets one calendar year of input receives, as the instants at which each takes effect.
	// A count of zero means the year is answered by the system on every call.
	struct year_offsets
	{
		static constexpr size_t max_segments = 3;

		uint32_t generation = 0;
		uint8_t count = 0;
		std::array<uint64_t, max_segments> starts = {};
		std::array<int64_t, max_segments> offsets = {};

		int64_t at(const uint64_t ts) const
		{
			auto i = static_cast<size_t>(count) - 1;
			while (i > 0 && ts < starts[i]) --i;
			return offsets[i];
		}
	};

	// The system conversion costs microseconds and dates are converted per item, so each year is
	// sampled once instead. A rule set changes the offset at most twice a year, months apart: weekly
	// samples bracket every change and bisection places it to the millisecond. A year that does not
	// fit that shape is left to the system.
	year_offsets tabulate_year(const WORD year, const TIME_ZONE_INFORMATION& rules, const bool to_local)
	{
		const SYSTEMTIME first = {year, 1, 0, 1, 0, 0, 0, 0};
		const SYSTEMTIME next = {static_cast<WORD>(year + 1), 1, 0, 1, 0, 0, 0, 0};
		FILETIME first_time = {};
		FILETIME next_time = {};

		if (year >= 30827 || !SystemTimeToFileTime(&first, &first_time) || !SystemTimeToFileTime(&next, &next_time))
		{
			return {};
		}

		const auto begin = ft_to_ts(first_time);
		const auto last = ft_to_ts(next_time) - ticks_per_ms;
		auto before_time = begin;
		auto before = system_offset(begin, rules, to_local);
		if (!before) return {};

		year_offsets result;
		result.starts[0] = begin;
		result.offsets[0] = *before;
		result.count = 1;

		while (before_time < last)
		{
			const auto after_time = std::min(before_time + ticks_per_week, last);
			const auto after = system_offset(after_time, rules, to_local);
			if (!after) return {};

			if (*after != *before)
			{
				auto low = before_time;
				auto high = after_time;

				while (high - low > ticks_per_ms)
				{
					const auto middle = low + (high - low) / (2 * ticks_per_ms) * ticks_per_ms;
					const auto value = system_offset(middle, rules, to_local);
					if (value == before) low = middle;
					else if (value == after) high = middle;
					else return {};
				}

				if (result.count == year_offsets::max_segments) return {};
				result.starts[result.count] = high;
				result.offsets[result.count] = *after;
				++result.count;
				before = after;
			}

			before_time = after_time;
		}

		return result;
	}

	constexpr WORD first_tabulated_year = 1601;
	constexpr size_t tabulated_years = 512;

	core::mutex zone_mutex;
	_Guarded_by_(zone_mutex) std::array<std::array<year_offsets, tabulated_years>, 2> zone_years;
	_Guarded_by_(zone_mutex) DYNAMIC_TIME_ZONE_INFORMATION zone_identity = {};
	std::atomic_uint32_t zone_generation = 1;
	std::atomic_uint64_t zone_checked_at = 0;

	bool same_zone(const DYNAMIC_TIME_ZONE_INFORMATION& a, const DYNAMIC_TIME_ZONE_INFORMATION& b)
	{
		return a.Bias == b.Bias && a.StandardBias == b.StandardBias && a.DaylightBias == b.DaylightBias &&
		       a.DynamicDaylightTimeDisabled == b.DynamicDaylightTimeDisabled &&
		       memcmp(&a.StandardDate, &b.StandardDate, sizeof(SYSTEMTIME)) == 0 &&
		       memcmp(&a.DaylightDate, &b.DaylightDate, sizeof(SYSTEMTIME)) == 0 &&
		       wcsncmp(a.TimeZoneKeyName, b.TimeZoneKeyName, std::size(a.TimeZoneKeyName)) == 0;
	}

	// Tabulated years belong to the zone they were sampled in. The zone is rechecked at most once a
	// second, so a change of time zone takes effect within that second.
	uint32_t current_zone_generation()
	{
		constexpr uint64_t recheck_ms = 1000;
		const auto now = GetTickCount64();
		auto checked = zone_checked_at.load(std::memory_order_relaxed);

		if ((checked == 0 || now - checked >= recheck_ms) &&
		    zone_checked_at.compare_exchange_strong(checked, std::max<uint64_t>(now, 1), std::memory_order_relaxed))
		{
			DYNAMIC_TIME_ZONE_INFORMATION current = {};

			if (GetDynamicTimeZoneInformation(&current) != TIME_ZONE_ID_INVALID)
			{
				core::exclusive_lock lock(zone_mutex);

				if (!same_zone(current, zone_identity))
				{
					zone_identity = current;
					zone_generation.fetch_add(1, std::memory_order_relaxed);
				}
			}
		}

		return zone_generation.load(std::memory_order_relaxed);
	}

	bool current_zone_rules(const WORD year, TIME_ZONE_INFORMATION& rules)
	{
		DYNAMIC_TIME_ZONE_INFORMATION current = {};

		if (GetDynamicTimeZoneInformation(&current) == TIME_ZONE_ID_INVALID ||
		    !GetTimeZoneInformationForYear(year, &current, &rules))
		{
			return false;
		}

		// With automatic daylight adjustment turned off the zone keeps its standard offset all year.
		if (current.DynamicDaylightTimeDisabled)
		{
			rules.StandardDate.wMonth = 0;
			rules.DaylightDate.wMonth = 0;
		}

		return true;
	}

	std::optional<uint64_t> convert_current_zone(const uint64_t ts, const WORD year, const bool to_local)
	{
		const auto slot = static_cast<size_t>(year - first_tabulated_year);

		if (slot < tabulated_years)
		{
			const auto generation = current_zone_generation();
			year_offsets offsets;

			{
				core::shared_lock lock(zone_mutex);
				offsets = zone_years[to_local][slot];
			}

			if (offsets.generation != generation)
			{
				TIME_ZONE_INFORMATION rules = {};
				if (!current_zone_rules(year, rules)) return {};
				offsets = tabulate_year(year, rules, to_local);
				offsets.generation = generation;

				core::exclusive_lock lock(zone_mutex);
				zone_years[to_local][slot] = offsets;
			}

			if (offsets.count > 0) return add_offset(ts, offsets.at(ts));
		}

		TIME_ZONE_INFORMATION rules = {};
		if (!current_zone_rules(year, rules)) return {};
		const auto offset = system_offset(ts, rules, to_local);
		return offset ? add_offset(ts, *offset) : std::nullopt;
	}
}

static uint64_t convert_time_zone(const uint64_t ts, const TIME_ZONE_INFORMATION* zone, const bool to_local)
{
	if (ts == 0) return 0;
	const auto ft = ts_to_ft(ts);
	SYSTEMTIME source = {};

	if (FileTimeToSystemTime(&ft, &source))
	{
		if (zone)
		{
			if (const auto offset = system_offset(ts, *zone, to_local))
			{
				if (const auto converted = add_offset(ts, *offset)) return *converted;
			}
		}
		else if (const auto converted = convert_current_zone(ts, source.wYear, to_local))
		{
			return *converted;
		}
	}

	core::log_once(__FUNCTION__, "Cannot convert a timestamp between UTC and local time");
	return ts;
}

uint64_t platform::utc_to_local(const uint64_t ts, const TIME_ZONE_INFORMATION* zone)
{
	return convert_time_zone(ts, zone, true);
}

uint64_t platform::local_to_utc(const uint64_t ts, const TIME_ZONE_INFORMATION* zone)
{
	return convert_time_zone(ts, zone, false);
}

uint64_t platform::utc_to_local(const uint64_t ts)
{
	return utc_to_local(ts, nullptr);
}

uint64_t platform::local_to_utc(const uint64_t ts)
{
	return local_to_utc(ts, nullptr);
}

std::vector<uint64_t> platform::tabulated_time_zone_conversions(const std::span<const uint64_t> stamps,
                                                                const TIME_ZONE_INFORMATION& zone, const bool to_local)
{
	std::map<WORD, year_offsets> years;
	std::vector<uint64_t> result;
	result.reserve(stamps.size());

	for (const auto ts : stamps)
	{
		const auto ft = ts_to_ft(ts);
		SYSTEMTIME source = {};
		std::optional<uint64_t> converted;

		if (ts != 0 && FileTimeToSystemTime(&ft, &source))
		{
			auto found = years.find(source.wYear);
			if (found == years.end())
				found = years.emplace(source.wYear, tabulate_year(source.wYear, zone, to_local)).first;
			if (found->second.count > 0) converted = add_offset(ts, found->second.at(ts));
		}

		result.push_back(converted.value_or(0));
	}

	return result;
}

uint64_t platform::time_zone_system_queries()
{
	return time_zone_queries;
}

core::date_t platform::dos_date_to_ts(const uint16_t dos_date, const uint16_t dos_time)
{
	FILETIME ft_local = {};
	// A zip/archive entry can carry an out-of-range DOS date; treat that as "no date" rather than
	// reading whatever happened to be on the stack.
	if (!DosDateTimeToFileTime(dos_date, dos_time, &ft_local)) return {};
	return core::date_t(local_to_utc(ft_to_ts(ft_local)));
}

std::string platform::format_date_time(const core::date_t d)
{
	constexpr LCID locale = LOCALE_USER_DEFAULT;
	constexpr int size = 128;
	wchar_t sz_date[size] = {0};
	wchar_t sz_time[size] = {0};
	SYSTEMTIME st;
	constexpr DWORD flags = DATE_SHORTDATE;
	const auto ft = ts_to_ft(d._i);

	if (d.is_valid())
	{
		if (FileTimeToSystemTime(&ft, &st))
		{
			GetDateFormatW(locale, flags, &st, nullptr, sz_date, size);
			GetTimeFormatW(locale, 0, &st, nullptr, sz_time, size);

			return std::format("{} {}", core::utf16_to_utf8(sz_date), core::utf16_to_utf8(sz_time));
		}
	}

	return {};
}

std::string platform::format_date(const core::date_t d)
{
	constexpr LCID locale = LOCALE_USER_DEFAULT;
	constexpr int size = 128;
	wchar_t sz[size] = {0};
	SYSTEMTIME st;
	constexpr DWORD flags = DATE_SHORTDATE;
	const auto ft = ts_to_ft(d._i);

	if (d.is_valid() && FileTimeToSystemTime(&ft, &st) && GetDateFormatW(locale, flags, &st, nullptr, sz, size))
	{
		return core::utf16_to_utf8(sz);
	}

	return {};
}

std::string platform::format_time(const core::date_t d)
{
	constexpr LCID locale = LOCALE_USER_DEFAULT;
	constexpr int size = 128;
	wchar_t sz[size] = {0};
	SYSTEMTIME st;
	const auto ft = ts_to_ft(d._i);

	if (FileTimeToSystemTime(&ft, &st) && GetTimeFormatW(locale, 0, &st, nullptr, sz, size))
	{
		return core::utf16_to_utf8(sz);
	}

	return {};
}

bool platform::created_date(const core::file_path path, const core::date_t dt)
{
	const auto w = to_file_system_path(path);

	BOOL result = FALSE;
	const HANDLE h = CreateFile(w.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
	                            FILE_ATTRIBUTE_NORMAL, nullptr);

	if (h != INVALID_HANDLE_VALUE)
	{
		const auto ft = ts_to_ft(dt._i);
		result = SetFileTime(h, &ft, nullptr, nullptr);
		CloseHandle(h);
	}

	return result != FALSE;
}

static thread_local bool t_is_ui_thread = false;

void platform::set_ui_thread()
{
	t_is_ui_thread = true;
}

bool platform::is_ui_thread()
{
	return t_is_ui_thread;
}

const uint32_t platform::detail::wait_timed_out = WAIT_TIMEOUT - WAIT_OBJECT_0;

uint32_t platform::detail::wait_events(const std::vector<std::reference_wrapper<const core::thread_event>>& events,
                                       const uint32_t timeout_ms)
{
	constexpr auto max_events = 64;
	core::assert_true(events.size() <= max_events);

	if (s_ui_thread_wait)
	{
		if (const auto result = s_ui_thread_wait(events, false, timeout_ms)) return *result;
	}

	// WaitForMultipleObjects cannot exceed MAXIMUM_WAIT_OBJECTS; clamp in release builds too so
	// an over-long list cannot overrun the stack array.
	const auto count = static_cast<uint32_t>(std::min<size_t>(events.size(), max_events));
	HANDLE handles[max_events];
	for (auto i = 0u; i < count; ++i) handles[i] = events[i].get()._h;
	const auto wait_result = WaitForMultipleObjects(count, handles, FALSE, timeout_ms ? timeout_ms : INFINITE);
	return wait_result - WAIT_OBJECT_0;
}

bool platform::is_valid_file_name(const std::string_view name)
{
	static constexpr std::string_view invalid_chars = "\\/:*?\"<>|"; // Common invalid characters
	static constexpr std::string_view reserved_names[] = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2",
	                                                      "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
	                                                      "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
	                                                      "LPT6", "LPT7", "LPT8", "LPT9"};

	if (name.empty())
	{
		return false;
	}

	// Windows silently drops a trailing dot or space, so the file would not carry the name shown.
	if (name.back() == '.' || name.back() == ' ')
	{
		return false;
	}

	auto i = name.begin();
	while (i < name.end())
	{
		const auto c = core::pop_utf8_char(i, name.end());

		if (c < 128 && (c < 32 || invalid_chars.find(static_cast<char>(c)) != std::string_view::npos))
		{
			return false;
		}
	}

	// A device name stays reserved when it carries an extension: CON.txt is still the console.
	const auto stem = name.substr(0, name.find('.'));

	for (const auto& reserved : reserved_names)
	{
		if (core::icmp(reserved, stem) == 0)
		{
			return false;
		}
	}

	return true;
}

namespace
{
	void bind_console_streams()
	{
		// An agent session's stdout is the protocol's and its stderr the client's: there is no console to find.
		if (platform::is_agent_session()) return;
		const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
		DWORD mode = 0;
		if (output && output != INVALID_HANDLE_VALUE)
		{
			const auto type = GetFileType(output);
			if (type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK || GetConsoleMode(output, &mode)) return;
		}
		if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
		const auto console = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		                                 OPEN_EXISTING, 0, nullptr);
		if (console != INVALID_HANDLE_VALUE)
		{
			SetStdHandle(STD_OUTPUT_HANDLE, console);
			SetStdHandle(STD_ERROR_HANDLE, console);
		}
	}
}

core::pointi platform::cursor_position()
{
	POINT point{};
	return GetCursorPos(&point) ? core::pointi(point.x, point.y) : core::pointi(-1, -1);
}

core::sizei platform::primary_screen_size()
{
	return {GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

int platform::primary_screen_dpi()
{
	const auto dc = GetDC(nullptr);
	if (!dc) return 96;
	const auto dpi = GetDeviceCaps(dc, LOGPIXELSX);
	ReleaseDC(nullptr, dc);
	return dpi > 0 ? dpi : 96;
}

std::string platform::last_error_message()
{
	const auto error = GetLastError();
	if (!error) return {};
	LPWSTR buffer = nullptr;
	const auto length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
	                                       FORMAT_MESSAGE_IGNORE_INSERTS,
	                                   nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
	                                   reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
	if (!length || !buffer) return {};
	const std::string result = core::utf16_to_utf8(std::wstring_view(buffer, length));
	LocalFree(buffer);
	return result;
}

void platform::show_error(const std::string_view text)
{
	if (is_agent_session())
	{
		detail::write_agent_diagnostic(text);
		return;
	}

	const auto title = core::utf8_to_utf16(core::app_name());
	MessageBoxW(nullptr, core::utf8_to_utf16(text).c_str(), title.c_str(), MB_OK | MB_ICONERROR);
}

void platform::attach_console()
{
	bind_console_streams();
}

void platform::write_stdout(const std::string_view text)
{
	bind_console_streams();
	const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
	if (output && output != INVALID_HANDLE_VALUE)
	{
		size_t offset = 0;
		while (offset < text.size())
		{
			const auto wanted = static_cast<DWORD>(std::min<size_t>(text.size() - offset, UINT32_MAX));
			DWORD written = 0;
			if (!WriteFile(output, text.data() + offset, wanted, &written, nullptr) || written == 0) break;
			offset += written;
		}
		if (offset == text.size()) return;
	}
	std::fwrite(text.data(), 1, text.size(), stdout);
	std::fflush(stdout);
}

size_t platform::read_stdin(char* const buffer, const size_t capacity)
{
	if (!buffer || !capacity) return 0;
	bind_console_streams();
	const auto input = GetStdHandle(STD_INPUT_HANDLE);
	if (input && input != INVALID_HANDLE_VALUE)
	{
		DWORD read = 0;
		if (ReadFile(input, buffer, static_cast<DWORD>(std::min<size_t>(capacity, UINT32_MAX)), &read, nullptr))
			return static_cast<size_t>(read);
		if (GetLastError() == ERROR_BROKEN_PIPE) return 0;
	}
	return std::fread(buffer, 1, capacity, stdin);
}
