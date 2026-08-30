// media_tests.cpp - libdesktop-platform's Windows image services, which stand on COM and WIC: a load in each COM
// apartment a caller's thread may be in, a compound document's metafile preview, and a TIFF's EXIF orientation. The
// portable contracts of the same services are in platform_media_tests.cpp.

#include "libdesktop/platform.h"
#include "test.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <ole2.h>
#include <propidl.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <future>
#include <thread>

using namespace std::literals;

namespace
{
	void fixture_word(std::vector<uint8_t>& bytes, const size_t offset, const uint16_t value)
	{
		bytes[offset] = static_cast<uint8_t>(value);
		bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
	}

	void fixture_dword(std::vector<uint8_t>& bytes, const size_t offset, const uint32_t value)
	{
		fixture_word(bytes, offset, static_cast<uint16_t>(value));
		fixture_word(bytes, offset + 2, static_cast<uint16_t>(value >> 16));
	}

	constexpr std::array<uint32_t, 6> wic_fixture_colors{0xffff0000, 0xff00ff00, 0xff0000ff,
	                                                     0xffffff00, 0xff00ffff, 0xffff00ff};

	std::vector<uint8_t> wic_tiff_fixture(const uint16_t orientation)
	{
		// A single-strip, uncompressed 2x3 RGB TIFF with an EXIF orientation tag.
		constexpr uint32_t samples_offset = 8 + 2 + 11 * 12 + 4;
		constexpr uint32_t pixels_offset = samples_offset + 6;
		const std::array<std::array<uint32_t, 4>, 11> fields{{{256, 3, 1, 2},
		                                                      {257, 3, 1, 3},
		                                                      {258, 3, 3, samples_offset},
		                                                      {259, 3, 1, 1},
		                                                      {262, 3, 1, 2},
		                                                      {273, 4, 1, pixels_offset},
		                                                      {274, 3, 1, orientation},
		                                                      {277, 3, 1, 3},
		                                                      {278, 4, 1, 3},
		                                                      {279, 4, 1, 18},
		                                                      {284, 3, 1, 1}}};
		std::vector<uint8_t> bytes(pixels_offset + wic_fixture_colors.size() * 3);
		bytes[0] = bytes[1] = 'I';
		fixture_word(bytes, 2, 42);
		fixture_dword(bytes, 4, 8);
		fixture_word(bytes, 8, static_cast<uint16_t>(fields.size()));
		for (size_t i = 0; i < fields.size(); ++i)
		{
			const auto offset = 10 + i * 12;
			fixture_word(bytes, offset, static_cast<uint16_t>(fields[i][0]));
			fixture_word(bytes, offset + 2, static_cast<uint16_t>(fields[i][1]));
			fixture_dword(bytes, offset + 4, fields[i][2]);
			fixture_dword(bytes, offset + 8, fields[i][3]);
		}
		for (size_t i = 0; i < 3; ++i) fixture_word(bytes, samples_offset + i * 2, 8);
		for (size_t i = 0; i < wic_fixture_colors.size(); ++i)
		{
			const auto color = wic_fixture_colors[i];
			bytes[pixels_offset + i * 3] = static_cast<uint8_t>(color >> 16);
			bytes[pixels_offset + i * 3 + 1] = static_cast<uint8_t>(color >> 8);
			bytes[pixels_offset + i * 3 + 2] = static_cast<uint8_t>(color);
		}
		return bytes;
	}

	std::vector<uint8_t> compound_preview_fixture()
	{
		using Microsoft::WRL::ComPtr;
		ComPtr<ILockBytes> bytes;
		if (FAILED(CreateILockBytesOnHGlobal(nullptr, TRUE, &bytes))) return {};
		ComPtr<IStorage> storage;
		if (FAILED(StgCreateDocfileOnILockBytes(bytes.Get(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0,
		                                        &storage)))
			return {};
		ComPtr<IPropertySetStorage> sets;
		if (FAILED(storage.As(&sets))) return {};
		ComPtr<IPropertyStorage> properties;
		if (FAILED(sets->Create(FMTID_SummaryInformation, nullptr, PROPSETFLAG_DEFAULT,
		                        STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, &properties)))
			return {};

		const HDC dc = CreateMetaFileW(nullptr);
		if (!dc) return {};
		const RECT rectangle{0, 0, 640, 480};
		FillRect(dc, &rectangle, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
		const HMETAFILE metafile = CloseMetaFile(dc);
		if (!metafile) return {};
		const auto metafile_size = GetMetaFileBitsEx(metafile, 0, nullptr);
		std::vector<uint8_t> thumbnail(12 + metafile_size);
		const auto copied = GetMetaFileBitsEx(metafile, metafile_size, thumbnail.data() + 12);
		DeleteMetaFile(metafile);
		if (copied != metafile_size) return {};
		const DWORD format = CF_METAFILEPICT;
		std::memcpy(thumbnail.data(), &format, sizeof(format));
		CLIPDATA clip{static_cast<ULONG>(thumbnail.size() + sizeof(LONG)), -1, thumbnail.data()};
		PROPVARIANT value{};
		PropVariantInit(&value);
		value.vt = VT_CF;
		value.pclipdata = &clip;
		PROPSPEC spec{};
		spec.ulKind = PRSPEC_PROPID;
		spec.propid = PIDSI_THUMBNAIL;
		const auto written = properties->WriteMultiple(1, &spec, &value, PID_FIRST_USABLE);
		value.vt = VT_EMPTY;
		value.pclipdata = nullptr;
		PropVariantClear(&value);
		if (FAILED(written) || FAILED(properties->Commit(STGC_DEFAULT)) || FAILED(storage->Commit(STGC_DEFAULT)))
			return {};
		properties.Reset();
		sets.Reset();
		storage.Reset();

		STATSTG stat{};
		if (FAILED(bytes->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > static_cast<ULONGLONG>(SIZE_MAX))
			return {};
		HGLOBAL memory{};
		if (FAILED(GetHGlobalFromILockBytes(bytes.Get(), &memory))) return {};
		const auto* input = static_cast<const uint8_t*>(GlobalLock(memory));
		if (!input) return {};
		std::vector<uint8_t> result(input, input + static_cast<size_t>(stat.cbSize.QuadPart));
		GlobalUnlock(memory);
		return result;
	}

	void should_reject_empty_compound_preview()
	{
		const auto result = platform::load_compound_preview(std::span<const uint8_t>{});
		assert_equal(true, result.error == platform::image_load_error::invalid_data, "empty compound preview",
		             "input validation");
	}

	void should_balance_image_com_apartments()
	{
		const auto bytes = wic_tiff_fixture(1);
		auto run_existing_apartment = [&](const DWORD model)
		{
			std::promise<bool> promise;
			auto result = promise.get_future();
			std::thread worker([&bytes, model, promise = std::move(promise)]() mutable
			{
				try
				{
					const auto initialized = CoInitializeEx(nullptr, model);
					if (FAILED(initialized))
					{
						promise.set_value(false);
						return;
					}
					const auto loaded = platform::load_image_memory(std::span<const uint8_t>(bytes.data(),
					                                                                         bytes.size()),
					                                                {});
					APTTYPE type{};
					APTTYPEQUALIFIER qualifier{};
					const bool survives = SUCCEEDED(CoGetApartmentType(&type, &qualifier));
					promise.set_value(loaded.success() && survives);
					if (initialized == S_OK || initialized == S_FALSE) CoUninitialize();
				}
				catch (...)
				{
					promise.set_value(false);
				}
			});
			worker.join();
			return result.get();
		};

		std::promise<bool> fresh_promise;
		auto fresh_result = fresh_promise.get_future();
		std::thread fresh([&bytes, promise = std::move(fresh_promise)]() mutable
		{
			try
			{
				const auto loaded = platform::load_image_memory(std::span<const uint8_t>(bytes.data(), bytes.size()),
				                                                {});
				APTTYPE type{};
				APTTYPEQUALIFIER qualifier{};
				// A thread that never joined COM is in the process's implicit MTA when one exists - as it does
				// while the sound engine plays through WASAPI - and in no apartment otherwise.
				const auto apartment = CoGetApartmentType(&type, &qualifier);
				const bool still_initialized = SUCCEEDED(apartment) && qualifier != APTTYPEQUALIFIER_IMPLICIT_MTA;
				promise.set_value(loaded.success() && !still_initialized);
			}
			catch (...)
			{
				promise.set_value(false);
			}
		});
		fresh.join();
		assert_equal(true, fresh_result.get(), "fresh COM apartment", "WIC lifecycle");
		assert_equal(true, run_existing_apartment(COINIT_APARTMENTTHREADED), "existing STA apartment", "WIC lifecycle");
		assert_equal(true, run_existing_apartment(COINIT_MULTITHREADED), "existing MTA apartment", "WIC lifecycle");
	}

	void should_render_compound_preview()
	{
		const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		assert_equal(true, SUCCEEDED(initialized), "compound COM apartment", "preview setup");
		if (FAILED(initialized)) return;
		struct apartment_cleanup
		{
			HRESULT initialized;
			~apartment_cleanup()
			{
				if (initialized == S_OK || initialized == S_FALSE) CoUninitialize();
			}
		} cleanup{initialized};

		const auto bytes = compound_preview_fixture();
		assert_equal(true, !bytes.empty(), "compound fixture", "preview setup");
		if (bytes.empty()) return;
		const std::span<const uint8_t> encoded(bytes.data(), bytes.size());
		const auto decoded = platform::load_compound_preview(encoded);
		assert_equal(true, decoded.success(), "compound preview decode", "WIC metafile service");
		if (decoded.image)
		{
			const auto dimensions = decoded.image->dimensions();
			assert_equal(640, dimensions.cx, "compound width", "WIC metafile service");
			assert_equal(480, dimensions.cy, "compound height", "WIC metafile service");
			assert_equal(640u, decoded.source_width, "compound source width", "metadata");
			assert_equal(480u, decoded.source_height, "compound source height", "metadata");
		}

		platform::image_load_options limited;
		limited.max_decoded_bytes = 640ull * 480 * sizeof(uint32_t) - 1;
		const auto refused = platform::load_compound_preview(encoded, limited);
		assert_equal(true, refused.error == platform::image_load_error::too_large, "compound decoded-byte limit",
		             "bounded preview service");

		limited = {};
		limited.target_width = limited.target_height = 64;
		limited.thumbnail = true;
		const auto thumbnail = platform::load_compound_preview(encoded, limited);
		assert_equal(true, thumbnail.success(), "compound thumbnail", "bounded preview service");
		if (thumbnail.image)
		{
			const auto dimensions = thumbnail.image->dimensions();
			assert_equal(64, dimensions.cx, "thumbnail width", "bounded preview service");
			assert_equal(48, dimensions.cy, "thumbnail height", "bounded preview service");
		}

		limited.cancelled = []
		{
			return true;
		};
		const auto stopped = platform::load_compound_preview(encoded, limited);
		assert_equal(true, stopped.error == platform::image_load_error::cancelled, "compound cancellation",
		             "bounded preview service");
	}

	void should_turn_a_tiff_upright_by_its_orientation()
	{
		const std::array<std::array<size_t, 6>, 8> source_indexes{{{0, 1, 2, 3, 4, 5},
		                                                           {1, 0, 3, 2, 5, 4},
		                                                           {5, 4, 3, 2, 1, 0},
		                                                           {4, 5, 2, 3, 0, 1},
		                                                           {0, 2, 4, 1, 3, 5},
		                                                           {4, 2, 0, 5, 3, 1},
		                                                           {5, 3, 1, 4, 2, 0},
		                                                           {1, 3, 5, 0, 2, 4}}};
		for (uint16_t orientation = 1; orientation <= 8; ++orientation)
		{
			const auto oriented_bytes = wic_tiff_fixture(orientation);
			const std::span<const uint8_t> oriented(oriented_bytes.data(), oriented_bytes.size());
			const auto stored = platform::load_image_memory(oriented, {});
			assert_equal(true, stored.success(), "stored TIFF orientation", "WIC metadata");
			if (stored.image)
			{
				const auto dimensions = stored.image->dimensions();
				assert_equal(2, dimensions.cx, "stored TIFF width", "WIC metadata");
				assert_equal(3, dimensions.cy, "stored TIFF height", "WIC metadata");
				assert_equal(orientation, stored.stored_orientation, "stored orientation", "WIC metadata");
			}

			platform::image_load_options upright_options;
			upright_options.apply_orientation = true;
			const auto upright = platform::load_image_memory(oriented, upright_options);
			assert_equal(true, upright.success(), "upright TIFF orientation", "WIC transform");
			if (upright.image)
			{
				const auto dimensions = upright.image->dimensions();
				const auto expected_width = orientation >= 5 ? 3 : 2;
				const auto expected_height = orientation >= 5 ? 2 : 3;
				assert_equal(expected_width, dimensions.cx, "upright TIFF width", "WIC transform");
				assert_equal(expected_height, dimensions.cy, "upright TIFF height", "WIC transform");
				assert_equal(static_cast<uint16_t>(1), upright.stored_orientation, "upright orientation",
				             "WIC transform");
				for (size_t i = 0; i < 6; ++i)
				{
					const auto y = static_cast<int>(i / expected_width);
					const auto x = static_cast<int>(i % expected_width);
					const auto* row = reinterpret_cast<const uint32_t*>(upright.image->pixels_line(y));
					assert_equal(wic_fixture_colors[source_indexes[orientation - 1][i]], row[x], "upright TIFF pixels",
					             "WIC transform");
				}
			}
		}

	}
}

void register_platform_media_win_tests(test_registry& tests)
{
	tests.add("Should reject empty compound previews"s, should_reject_empty_compound_preview);
	tests.add("Should render compound previews"s, should_render_compound_preview);
	tests.add("Should balance image COM apartments"s, should_balance_image_com_apartments);
	tests.add("Should turn a TIFF upright by its orientation"s, should_turn_a_tiff_upright_by_its_orientation);
}
