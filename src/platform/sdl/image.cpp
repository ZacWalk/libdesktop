// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Image decoding over SDL, answering as the Windows backend's WIC decoding answers: PNG and BMP through SDL3
// and JPEG through the system's libjpeg-turbo, loaded at run time, each into a top-down BGRA surface of straight alpha,
// under the same limits, reductions and EXIF orientation. Another format is one no decoder here has, which WIC answers
// as it answers one it has no codec for. Compound-document previews are Windows' alone. A surface is encoded as PNG
// through SDL3 too.

#include "libdesktop/platform.h"
#include "../posix/system.h"

#include <SDL3/SDL.h>

#if defined(LIBDESKTOP_STATIC_JPEG) || !defined(__APPLE__)
#define LIBDESKTOP_USE_LIBJPEG 1
// jpeglib.h needs FILE and size_t declared before it.
#include <cstdio>
#include <jpeglib.h>
#ifndef LIBDESKTOP_STATIC_JPEG
#include <dlfcn.h>
#endif
#else
#define LIBDESKTOP_USE_LIBJPEG 0
#include <cstdio>
#endif
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <csetjmp>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	// The longest side a bounded load takes, as on Windows.
	constexpr uint32_t max_bounded_side = 100000;

	enum class image_kind
	{
		unknown,
		png,
		jpeg,
		bmp
	};

	std::string_view name_of(const image_kind kind)
	{
		switch (kind)
		{
		case image_kind::png: return "PNG";
		case image_kind::jpeg: return "JPEG";
		case image_kind::bmp: return "BMP";
		default: return "image";
		}
	}

	// What a picture's container says of it before a pixel is decoded.
	struct image_header
	{
		image_kind kind = image_kind::unknown;
		uint32_t width = 0;
		uint32_t height = 0;
		uint16_t orientation = 1;
	};

	bool sideways(const uint16_t orientation)
	{
		return orientation >= 5 && orientation <= 8;
	}

	uint16_t read_u16(const uint8_t* const p, const bool little)
	{
		return static_cast<uint16_t>(little ? p[0] | p[1] << 8 : p[0] << 8 | p[1]);
	}

	uint32_t read_u32(const uint8_t* const p, const bool little)
	{
		const uint32_t b0 = p[0];
		const uint32_t b1 = p[1];
		const uint32_t b2 = p[2];
		const uint32_t b3 = p[3];
		return little ? b0 | b1 << 8 | b2 << 16 | b3 << 24 : b0 << 24 | b1 << 16 | b2 << 8 | b3;
	}

	bool has_at(const std::span<const uint8_t> bytes, const size_t offset, const std::string_view text)
	{
		return bytes.size() >= offset + text.size() &&
		       std::equal(text.begin(), text.end(), bytes.begin() + static_cast<ptrdiff_t>(offset),
		                  [](const char c, const uint8_t b) { return static_cast<uint8_t>(c) == b; });
	}

	image_kind kind_of(const std::span<const uint8_t> bytes)
	{
		if (has_at(bytes, 0, "\x89PNG\r\n\x1a\n")) return image_kind::png;
		if (has_at(bytes, 0, "\xff\xd8\xff")) return image_kind::jpeg;
		if (has_at(bytes, 0, "BM")) return image_kind::bmp;
		return image_kind::unknown;
	}

	// The size IHDR gives, the chunk a PNG must have first.
	std::optional<image_header> png_header(const std::span<const uint8_t> bytes)
	{
		if (bytes.size() < 33 || read_u32(&bytes[8], false) != 13 || !has_at(bytes, 12, "IHDR")) return {};

		const auto width = read_u32(&bytes[16], false);
		const auto height = read_u32(&bytes[20], false);
		if (width == 0 || height == 0 || width > INT32_MAX || height > INT32_MAX) return {};
		return image_header{image_kind::png, width, height, 1};
	}

	// The size the info header gives, for the headers, depths and compressions SDL decodes.
	std::optional<image_header> bmp_header(const std::span<const uint8_t> bytes)
	{
		constexpr uint32_t uncompressed = 0;
		constexpr uint32_t rle8 = 1;
		constexpr uint32_t rle4 = 2;
		constexpr uint32_t bitfields = 3;

		if (bytes.size() < 26) return {};

		const auto info_size = read_u32(&bytes[14], true);
		int64_t width = 0;
		int64_t height = 0;
		uint16_t depth = 0;
		uint32_t compression = uncompressed;

		if (info_size == 12)
		{
			width = read_u16(&bytes[18], true);
			height = read_u16(&bytes[20], true);
			depth = read_u16(&bytes[24], true);
		}
		else if (info_size >= 40 && bytes.size() >= 34)
		{
			width = static_cast<int32_t>(read_u32(&bytes[18], true));
			height = static_cast<int32_t>(read_u32(&bytes[22], true));
			depth = read_u16(&bytes[28], true);
			compression = read_u32(&bytes[30], true);
		}
		else return {};

		// A negative height is a picture stored top row first.
		if (height < 0) height = -height;

		const auto is_depth = depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16 || depth == 24 ||
		                      depth == 32;
		const auto is_compression = compression == uncompressed || compression == rle8 || compression == rle4 ||
		                            compression == bitfields;
		if (width <= 0 || height <= 0 || height > INT32_MAX || !is_depth || !is_compression) return {};
		return image_header{image_kind::bmp, static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
	}

	// The orientation the EXIF in an APP1 block gives in its first IFD, or 1 where it gives none.
	uint16_t exif_orientation(const std::span<const uint8_t> block)
	{
		constexpr std::string_view exif_name("Exif\0\0", 6);
		if (block.size() < exif_name.size() + 8 || !has_at(block, 0, exif_name)) return 1;

		const auto tiff = block.subspan(exif_name.size());
		const auto little = tiff[0] == 'I' && tiff[1] == 'I';
		if ((!little && (tiff[0] != 'M' || tiff[1] != 'M')) || read_u16(&tiff[2], little) != 42) return 1;

		const size_t ifd = read_u32(&tiff[4], little);
		if (ifd > tiff.size() - 2) return 1;

		const size_t count = read_u16(&tiff[ifd], little);

		for (size_t i = 0; i != count; ++i)
		{
			const auto entry = ifd + 2 + i * 12;
			if (entry + 12 > tiff.size()) break;

			// A SHORT keeps its value in the first two bytes of the entry's last four.
			if (read_u16(&tiff[entry], little) == 0x0112 && read_u16(&tiff[entry + 2], little) == 3)
			{
				const auto value = read_u16(&tiff[entry + 8], little);
				return value >= 1 && value <= 8 ? value : 1;
			}
		}

		return 1;
	}

#if LIBDESKTOP_USE_LIBJPEG
	// libjpeg is loaded at run time, never linked: a program that links a libjpeg of its own - libfiles' static
	// libjpeg-turbo, in Diffractor and ImageWalker - keeps that copy for its own calls, and these reach the system's
	// library, whose jpeglib.h they were compiled against, whatever the program's link order.
	struct jpeg_library
	{
		decltype(&::jpeg_std_error) std_error = nullptr;
		decltype(&::jpeg_CreateDecompress) create_decompress = nullptr;
		decltype(&::jpeg_destroy_decompress) destroy_decompress = nullptr;
		decltype(&::jpeg_save_markers) save_markers = nullptr;
		decltype(&::jpeg_read_header) read_header = nullptr;
		decltype(&::jpeg_mem_src) mem_src = nullptr;
		decltype(&::jpeg_stdio_src) stdio_src = nullptr;
		decltype(&::jpeg_start_decompress) start_decompress = nullptr;
		decltype(&::jpeg_read_scanlines) read_scanlines = nullptr;
		decltype(&::jpeg_finish_decompress) finish_decompress = nullptr;
		bool loaded = false;
	};

	const jpeg_library& jpeg()
	{
		static const jpeg_library library = []
		{
			jpeg_library result;
#ifdef LIBDESKTOP_STATIC_JPEG
			// Statically linked against the caller-provided libjpeg target (e.g. libfiles::jpeg): call the
			// linked entry points directly and never open a system libjpeg at run time.
			result.std_error = &::jpeg_std_error;
			result.create_decompress = &::jpeg_CreateDecompress;
			result.destroy_decompress = &::jpeg_destroy_decompress;
			result.save_markers = &::jpeg_save_markers;
			result.read_header = &::jpeg_read_header;
			result.mem_src = &::jpeg_mem_src;
			result.stdio_src = &::jpeg_stdio_src;
			result.start_decompress = &::jpeg_start_decompress;
			result.read_scanlines = &::jpeg_read_scanlines;
			result.finish_decompress = &::jpeg_finish_decompress;
			result.loaded = true;
			return result;
#else
			// The library of the ABI jpeglib.h describes; RTLD_LOCAL keeps its symbols from the program's.
			const auto* const soname = platform::sys::libjpeg_library();
			auto* const handle = ::dlopen(soname, RTLD_NOW | RTLD_LOCAL);
			if (!handle)
			{
				core::log("image", std::format("JPEG decoding is unavailable: {}", ::dlerror()));
				return result;
			}

			const auto bind = [handle](auto& entry, const char* const name)
			{
				entry = reinterpret_cast<std::remove_reference_t<decltype(entry)>>(::dlsym(handle, name));
				return entry != nullptr;
			};
			result.loaded = bind(result.std_error, "jpeg_std_error") &&
			                bind(result.create_decompress, "jpeg_CreateDecompress") &&
			                bind(result.destroy_decompress, "jpeg_destroy_decompress") &&
			                bind(result.save_markers, "jpeg_save_markers") &&
			                bind(result.read_header, "jpeg_read_header") && bind(result.mem_src, "jpeg_mem_src") &&
			                bind(result.stdio_src, "jpeg_stdio_src") &&
			                bind(result.start_decompress, "jpeg_start_decompress") &&
			                bind(result.read_scanlines, "jpeg_read_scanlines") &&
			                bind(result.finish_decompress, "jpeg_finish_decompress");
			if (!result.loaded)
				core::log("image", std::format("JPEG decoding is unavailable: {} lacks an entry point", soname));
			return result;
#endif
		}();
		return library;
	}

	// libjpeg reports an error by calling error_exit, which must not return, and a C++ exception must not unwind
	// through libjpeg's C frames: the error jumps back to the call guarding it instead.
	struct jpeg_errors
	{
		jpeg_error_mgr manager{};
		std::jmp_buf jump{};
		std::array<char, JMSG_LENGTH_MAX> message{};
	};

	[[noreturn]] void jpeg_fail(const j_common_ptr info)
	{
		auto* const errors = reinterpret_cast<jpeg_errors*>(info->err);
		(*info->err->format_message)(info, errors->message.data());
		std::longjmp(errors->jump, 1);
	}

	// A warning - data that ends early, a stray byte between markers - is libjpeg's to recover from, and is not
	// printed.
	void jpeg_quiet(j_common_ptr)
	{
	}

	// Runs body - libjpeg calls, leaving no object with a destructor between them and here for a jump to skip. False
	// where libjpeg reported an error, whose text is then in errors.message.
	template <typename Body> bool jpeg_guarded(jpeg_errors& errors, const Body& body)
	{
		if (setjmp(errors.jump) != 0) return false;
		body();
		return true;
	}

	// libjpeg gives CMYK as it is stored, which Adobe's applications store inverted, 255 for no ink, and mark so.
	void cmyk_to_bgra(const uint8_t* cmyk, uint8_t* bgra, const JDIMENSION width, const bool is_inverted)
	{
		for (JDIMENSION x = 0; x != width; ++x, cmyk += 4, bgra += 4)
		{
			// What each ink leaves of the light.
			const auto left = [cmyk, is_inverted](const int ink) -> uint32_t
			{
				return is_inverted ? cmyk[ink] : 255u - cmyk[ink];
			};
			const auto black = left(3);
			bgra[0] = static_cast<uint8_t>((left(2) * black + 127) / 255);
			bgra[1] = static_cast<uint8_t>((left(1) * black + 127) / 255);
			bgra[2] = static_cast<uint8_t>((left(0) * black + 127) / 255);
			bgra[3] = 255;
		}
	}

	// A libjpeg decompressor, over a JPEG in memory or a file read as libjpeg asks for it.
	class jpeg_reader
	{
		jpeg_errors _errors;
		jpeg_decompress_struct _info{};
		bool _is_created = false;

		// The markers kept are the APP1 blocks, for their EXIF.
		void read_header_markers()
		{
			jpeg().save_markers(&_info, JPEG_APP0 + 1, 0xffff);
			jpeg().read_header(&_info, TRUE);
		}

	public:
		jpeg_reader()
		{
			if (!jpeg().loaded) return;
			_info.err = jpeg().std_error(&_errors.manager);
			_errors.manager.error_exit = jpeg_fail;
			_errors.manager.output_message = jpeg_quiet;
			_is_created = jpeg_guarded(_errors,
			                           [this] { jpeg().create_decompress(&_info, JPEG_LIB_VERSION, sizeof(_info)); });
		}

		~jpeg_reader()
		{
			if (_is_created) jpeg().destroy_decompress(&_info);
		}

		jpeg_reader(const jpeg_reader&) = delete;
		jpeg_reader& operator=(const jpeg_reader&) = delete;

		std::string_view error() const { return _errors.message.data(); }

		// False where libjpeg could not read the header.
		bool read_header(const std::span<const uint8_t> bytes)
		{
			return _is_created && jpeg_guarded(_errors, [this, bytes]
			{
				jpeg().mem_src(&_info, bytes.data(), static_cast<unsigned long>(bytes.size()));
				read_header_markers();
			});
		}

		bool read_header(FILE* const file)
		{
			return _is_created && jpeg_guarded(_errors, [this, file]
			{
				jpeg().stdio_src(&_info, file);
				read_header_markers();
			});
		}

		image_header header() const
		{
			image_header result{image_kind::jpeg, _info.image_width, _info.image_height, 1};

			for (const auto* marker = _info.marker_list; marker != nullptr && result.orientation == 1;
			     marker = marker->next)
			{
				if (marker->marker == JPEG_APP0 + 1)
					result.orientation = exif_orientation({marker->data, marker->data_length});
			}

			return result;
		}

		// The picture at 1/denominator of its size, as straight BGRA; null where libjpeg could not decode it.
		core::surface_ptr decode(const unsigned denominator)
		{
			const auto is_cmyk = _info.jpeg_color_space == JCS_CMYK || _info.jpeg_color_space == JCS_YCCK;
			_info.out_color_space = is_cmyk ? JCS_CMYK : JCS_EXT_BGRA;
			_info.scale_num = 1;
			_info.scale_denom = denominator;

			if (!jpeg_guarded(_errors, [this] { jpeg().start_decompress(&_info); })) return {};

			auto result = std::make_shared<core::surface>();
			result->alloc(static_cast<int>(_info.output_width), static_cast<int>(_info.output_height),
			              core::pixel_format::bgra8);
			std::vector<uint8_t> cmyk(is_cmyk ? static_cast<size_t>(_info.output_width) * 4 : 0);
			const auto is_inverted = _info.saw_Adobe_marker != 0;
			auto* const surface = result.get();

			const auto is_decoded = jpeg_guarded(_errors, [&]
			{
				while (_info.output_scanline < _info.output_height)
				{
					auto* const line = surface->pixels_line(static_cast<int>(_info.output_scanline));
					JSAMPROW row = is_cmyk ? cmyk.data() : line;
					if (jpeg().read_scanlines(&_info, &row, 1) != 1) break;
					if (is_cmyk) cmyk_to_bgra(cmyk.data(), line, _info.output_width, is_inverted);
				}

				jpeg().finish_decompress(&_info);
			});

			return is_decoded ? result : nullptr;
		}
	};

	// The largest of libjpeg's reductions - an eighth, a quarter, a half - that still leaves the target's size, so a
	// large photograph is not decoded whole to make a small picture of it.
	unsigned jpeg_denominator(const image_header& header, const core::sizei target)
	{
		for (unsigned denominator = 8; denominator > 1; denominator /= 2)
		{
			if ((header.width + denominator - 1) / denominator >= static_cast<uint32_t>(target.cx) &&
			    (header.height + denominator - 1) / denominator >= static_cast<uint32_t>(target.cy))
				return denominator;
		}

		return 1;
	}
#endif

	bool jpeg_available()
	{
#if LIBDESKTOP_USE_LIBJPEG
		return jpeg().loaded;
#else
		return platform::sys::native_jpeg_available();
#endif
	}

	// Whether this SDL has its PNG decoder, which one built without its image code lacks: a PNG is then a picture no
	// decoder here reads, rather than a corrupt one.
	bool png_decodes()
	{
		static const bool is_available = []
		{
			// One transparent pixel.
			static constexpr std::array<uint8_t, 68> pixel{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00,
			                                               0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01,
			                                               0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f,
			                                               0x15, 0xc4, 0x89, 0x00, 0x00, 0x00, 0x0b, 0x49, 0x44, 0x41,
			                                               0x54, 0x78, 0xda, 0x63, 0x60, 0x00, 0x02, 0x00, 0x00, 0x05,
			                                               0x00, 0x01, 0xe9, 0xfa, 0xdc, 0xd8, 0x00, 0x00, 0x00, 0x00,
			                                               0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
			auto* const stream = SDL_IOFromConstMem(pixel.data(), pixel.size());
			auto* const surface = stream ? SDL_LoadPNG_IO(stream, true) : nullptr;
			const auto is_decoded = surface != nullptr;
			if (surface) SDL_DestroySurface(surface);
			return is_decoded;
		}();

		return is_available;
	}

	// A PNG or BMP as SDL decodes it, as a top-down BGRA surface of straight alpha; null with SDL's reason where SDL
	// cannot decode it.
	core::surface_ptr decode_with_sdl(const std::span<const uint8_t> bytes, const image_kind kind, std::string& why)
	{
		auto* const stream = SDL_IOFromConstMem(bytes.data(), bytes.size());
		auto* const loaded = !stream                   ? nullptr
		                     : kind == image_kind::png ? SDL_LoadPNG_IO(stream, true)
		                                               : SDL_LoadBMP_IO(stream, true);

		if (!loaded)
		{
			why = SDL_GetError();
			return {};
		}

		const core::scope_exit free_loaded([loaded] { SDL_DestroySurface(loaded); });

		// SDL brings a palette, a colour key and every packing it reads to the one form.
		auto* const converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_BGRA32);

		if (!converted)
		{
			why = SDL_GetError();
			return {};
		}

		const core::scope_exit free_converted([converted] { SDL_DestroySurface(converted); });

		auto result = std::make_shared<core::surface>();
		result->alloc(converted->w, converted->h, core::pixel_format::bgra8);
		const auto row_bytes = static_cast<size_t>(converted->w) * 4;
		const auto* const pixels = static_cast<const uint8_t*>(converted->pixels);

		for (auto y = 0; y < converted->h; ++y)
			std::memcpy(result->pixels_line(y), pixels + static_cast<size_t>(y) * static_cast<size_t>(converted->pitch),
			            row_bytes);

		return result;
	}

	// The checks WIC's loader makes of a frame before decoding it, in the order it makes them, and the size the options
	// reduce the frame to, in its stored orientation. False, with result.error set, where the load ends here.
	bool plan(const image_header& header, const platform::image_load_options& options, const bool cap_source,
	          platform::image_load_result& result, core::sizei& target, uint64_t& decoded_bytes)
	{
		if (cap_source && !options.thumbnail && (header.width > max_bounded_side || header.height > max_bounded_side))
		{
			result.error = platform::image_load_error::too_large;
			return false;
		}

		const auto is_turned = options.apply_orientation && sideways(header.orientation);
		result.source_width = is_turned ? header.height : header.width;
		result.source_height = is_turned ? header.width : header.height;
		result.stored_orientation = options.apply_orientation ? 1 : header.orientation;

		if (options.cancelled && options.cancelled())
		{
			result.error = platform::image_load_error::cancelled;
			return false;
		}

		if (options.max_pixels && static_cast<uint64_t>(header.width) * header.height > options.max_pixels)
		{
			result.error = platform::image_load_error::too_large;
			return false;
		}

		auto width = header.width;
		auto height = header.height;

		if (options.target_width && options.target_height)
		{
			const double upright_width = is_turned ? header.height : header.width;
			const double upright_height = is_turned ? header.width : header.height;

			if (options.thumbnail)
			{
				const auto scale = std::min(1.0, std::min(options.target_width / upright_width,
				                                          options.target_height / upright_height));
				const auto fitted_width = std::max(1u, static_cast<uint32_t>(upright_width * scale));
				const auto fitted_height = std::max(1u, static_cast<uint32_t>(upright_height * scale));
				width = is_turned ? fitted_height : fitted_width;
				height = is_turned ? fitted_width : fitted_height;
			}
			else
			{
				const auto fit = std::min(options.target_width / upright_width, options.target_height / upright_height);
				const auto divisor = fit <= .25 ? 4u : fit <= .5 ? 2u : 1u;
				width = (header.width + divisor - 1) / divisor;
				height = (header.height + divisor - 1) / divisor;
			}
		}

		if (width > std::numeric_limits<uint64_t>::max() / (static_cast<uint64_t>(height) * sizeof(uint32_t)))
		{
			result.error = platform::image_load_error::too_large;
			return false;
		}

		decoded_bytes = static_cast<uint64_t>(width) * height * sizeof(uint32_t);

		if (options.max_decoded_bytes && decoded_bytes > options.max_decoded_bytes)
		{
			result.error = platform::image_load_error::too_large;
			return false;
		}

		if (options.progress) options.progress(0, decoded_bytes);

		// Windows makes no picture of 4 GiB or more, and a surface's sides are ints.
		if (decoded_bytes > UINT_MAX)
		{
			result.error = platform::image_load_error::too_large;
			return false;
		}

		target = {static_cast<int>(width), static_cast<int>(height)};
		return true;
	}

	// The decoded picture brought to the planned size and turned upright where that was asked, then the checks WIC's
	// loader makes once it has decoded.
	void complete(core::surface_ptr image, const image_header& header, const core::sizei target,
	              const uint64_t decoded_bytes, const platform::image_load_options& options,
	              platform::image_load_result& result)
	{
		if (image->width() != static_cast<uint32_t>(target.cx) || image->height() != static_cast<uint32_t>(target.cy))
		{
			core::surface_ptr reduced;

			if (!core::area_downscale(image, reduced, target))
			{
				result.error = platform::image_load_error::invalid_data;
				return;
			}

			image = std::move(reduced);
		}

		if (options.apply_orientation && header.orientation != 1)
		{
			auto upright = image->transform(
				core::to_simple_transform(static_cast<core::orientation>(header.orientation)));

			if (!upright)
			{
				result.error = platform::image_load_error::too_large;
				return;
			}

			image = std::move(upright);
		}

		if (options.cancelled && options.cancelled())
		{
			result.error = platform::image_load_error::cancelled;
			return;
		}

		if (options.progress)
			options.progress(static_cast<uint64_t>(image->width()) * image->height() * sizeof(uint32_t), decoded_bytes);

		if (options.cancelled && options.cancelled())
		{
			result.error = platform::image_load_error::cancelled;
			return;
		}

		result.image = std::move(image);
	}

	std::string could_not_decode(const image_kind kind, const std::string_view why)
	{
		return why.empty() ? std::format("The {} could not be decoded.", name_of(kind))
		                   : std::format("The {} could not be decoded: {}", name_of(kind), why);
	}

	void decode_png_or_bmp(const std::span<const uint8_t> bytes, const image_kind kind,
	                       const platform::image_load_options& options, const bool cap_source,
	                       platform::image_load_result& result)
	{
		const auto header = kind == image_kind::png ? png_header(bytes) : bmp_header(bytes);

		if (!header)
		{
			result.error = platform::image_load_error::invalid_data;
			result.diagnostic = std::format("The {} header could not be read.", name_of(kind));
			return;
		}

		core::sizei target;
		uint64_t decoded_bytes = 0;
		if (!plan(*header, options, cap_source, result, target, decoded_bytes)) return;

		// SDL decodes the whole picture into one buffer, which it addresses in int.
		if (static_cast<uint64_t>(header->width) * header->height * 4 > INT_MAX)
		{
			result.error = platform::image_load_error::too_large;
			result.diagnostic = std::format("The {} is larger than SDL decodes.", name_of(kind));
			return;
		}

		std::string why;
		auto image = decode_with_sdl(bytes, kind, why);

		if (!image || image->width() != header->width || image->height() != header->height)
		{
			result.error = platform::image_load_error::invalid_data;
			result.diagnostic = image ? std::format("The {} is not the size its header gives.", name_of(kind))
			                          : could_not_decode(kind, why);
			return;
		}

		complete(std::move(image), *header, target, decoded_bytes, options, result);
	}

	void decode_jpeg(const std::span<const uint8_t> bytes, const platform::image_load_options& options,
	                 const bool cap_source, platform::image_load_result& result)
	{
#if LIBDESKTOP_USE_LIBJPEG
		jpeg_reader reader;

		if (!reader.read_header(bytes))
		{
			result.error = platform::image_load_error::invalid_data;
			result.diagnostic = could_not_decode(image_kind::jpeg, reader.error());
			return;
		}

		const auto header = reader.header();
		core::sizei target;
		uint64_t decoded_bytes = 0;
		if (!plan(header, options, cap_source, result, target, decoded_bytes)) return;

		auto image = reader.decode(jpeg_denominator(header, target));

		if (!image)
		{
			result.error = platform::image_load_error::invalid_data;
			result.diagnostic = could_not_decode(image_kind::jpeg, reader.error());
			return;
		}

		complete(std::move(image), header, target, decoded_bytes, options, result);
#else
		const auto info = platform::sys::probe_native_jpeg(bytes);
		if (!info)
		{
			result.error = platform::image_load_error::invalid_data;
			result.diagnostic = could_not_decode(image_kind::jpeg, {});
			return;
		}

		const image_header header{image_kind::jpeg, info->width, info->height, info->orientation};
		core::sizei target;
		uint64_t decoded_bytes = 0;
		if (!plan(header, options, cap_source, result, target, decoded_bytes)) return;

		std::string error;
		auto image = platform::sys::decode_native_jpeg(bytes, target, error);
		if (!image)
		{
			result.error = platform::image_load_error::invalid_data;
			result.diagnostic = could_not_decode(image_kind::jpeg, error);
			return;
		}

		complete(std::move(image), header, target, decoded_bytes, options, result);
#endif
	}

	platform::image_load_result finish(platform::image_load_result result)
	{
		if (!result.image && result.error == platform::image_load_error::none)
			result.error = platform::image_load_error::invalid_data;
		if (!result.diagnostic.empty()) return result;

		switch (result.error)
		{
		case platform::image_load_error::none: break;
		case platform::image_load_error::unavailable:
			result.diagnostic = "No decoder for the image is available.";
			break;
		case platform::image_load_error::invalid_data:
			result.diagnostic = "The image data could not be decoded.";
			break;
		case platform::image_load_error::too_large:
			result.diagnostic = "The image exceeds the configured source or decoded-memory limit.";
			break;
		case platform::image_load_error::io_error: result.diagnostic = "The image file could not be read."; break;
		case platform::image_load_error::cancelled: result.diagnostic = "Image decoding was cancelled."; break;
		}

		return result;
	}

	// Data in a format no decoder here has is answered with unknown: WIC's answer for such a file is io_error, as it
	// cannot open it as an image, and for such data invalid_data. Never unavailable, which says the decoder for a
	// format is missing.
	platform::image_load_result decode(const std::span<const uint8_t> bytes,
	                                   const platform::image_load_options& options, const bool cap_source,
	                                   const platform::image_load_error unknown)
	{
		platform::image_load_result result;
		const auto kind = kind_of(bytes);

		try
		{
			if (kind == image_kind::unknown)
			{
				result.error = unknown;
				result.diagnostic = "Not an image this platform decodes: PNG, JPEG or BMP.";
			}
			else if (kind == image_kind::png && !png_decodes())
			{
				result.error = platform::image_load_error::unavailable;
				result.diagnostic = "This SDL was built without its PNG decoder.";
			}
			else if (kind == image_kind::jpeg && !jpeg_available())
			{
				result.error = platform::image_load_error::unavailable;
				result.diagnostic = "JPEG decoding is unavailable on this platform.";
			}
			else if (kind == image_kind::jpeg) decode_jpeg(bytes, options, cap_source, result);
			else decode_png_or_bmp(bytes, kind, options, cap_source, result);
		}
		catch (const std::bad_alloc&)
		{
			result.image.reset();
			result.error = platform::image_load_error::too_large;
		}
		catch (const core::app_exception&)
		{
			result.image.reset();
			result.error = platform::image_load_error::too_large;
		}

		return finish(std::move(result));
	}

	// The whole file, or why not: it cannot be read, or is larger than a picture decoded in memory may come from.
	platform::image_load_error read_image_bytes(const core::file_path& path, std::vector<uint8_t>& bytes,
	                                            std::string& why)
	{
		const auto name = platform::to_file_system_path(path);
		const auto file = ::open(name.c_str(), O_RDONLY | O_CLOEXEC);

		if (file < 0)
		{
			why = std::strerror(errno);
			return platform::image_load_error::io_error;
		}

		const core::scope_exit close_file([file] { ::close(file); });
		struct stat status = {};

		if (::fstat(file, &status) != 0 || S_ISDIR(status.st_mode))
		{
			why = std::strerror(S_ISDIR(status.st_mode) ? EISDIR : errno);
			return platform::image_load_error::io_error;
		}

		if (status.st_size < 0 || static_cast<uint64_t>(status.st_size) > UINT_MAX)
		{
			why = "The file is larger than an image decoded here may be.";
			return platform::image_load_error::too_large;
		}

		bytes.resize(static_cast<size_t>(status.st_size));
		size_t done = 0;

		while (done < bytes.size())
		{
			const auto count = ::read(file, bytes.data() + done, bytes.size() - done);

			if (count < 0)
			{
				if (errno == EINTR) continue;
				why = std::strerror(errno);
				return platform::image_load_error::io_error;
			}

			if (count == 0) break;
			done += static_cast<size_t>(count);
		}

		bytes.resize(done);
		return platform::image_load_error::none;
	}

	std::optional<image_header> header_of(const std::span<const uint8_t> bytes)
	{
		switch (kind_of(bytes))
		{
		case image_kind::png: return png_header(bytes);
		case image_kind::bmp: return bmp_header(bytes);
		case image_kind::jpeg:
		{
#if LIBDESKTOP_USE_LIBJPEG
			jpeg_reader reader;
			if (!reader.read_header(bytes)) return {};
			return reader.header();
#else
			const auto info = platform::sys::probe_native_jpeg(bytes);
			if (!info) return {};
			return image_header{image_kind::jpeg, info->width, info->height, info->orientation};
#endif
		}
		default: return {};
		}
	}

	std::optional<platform::image_probe> probe_of(const std::optional<image_header>& header)
	{
		if (!header || header->width > max_bounded_side || header->height > max_bounded_side) return {};
		if (header->kind == image_kind::png && !png_decodes()) return {};

		platform::image_probe probe;
		probe.width = header->width;
		probe.height = header->height;
		probe.frame_count = 1;
		probe.orientation = header->orientation;
		probe.container = header->kind == image_kind::png ? "png" : header->kind == image_kind::jpeg ? "jpeg" : "bmp";
		// WIC's answer: any PNG may have alpha, and neither a JPEG nor a BMP is said to.
		probe.has_alpha = header->kind == image_kind::png;
		return probe;
	}

	struct file_closer
	{
		void operator()(FILE* file) const { std::fclose(file); }
	};
}

core::surface_ptr platform::load_image_file(const core::file_path& path)
{
	std::vector<uint8_t> bytes;
	std::string why;
	if (read_image_bytes(path, bytes, why) != image_load_error::none) return {};
	return decode(bytes, {}, false, image_load_error::io_error).image;
}

platform::image_load_result platform::load_image_file(const core::file_path& path,
                                                      const platform::image_load_options& options)
{
	std::vector<uint8_t> bytes;
	std::string why;
	const auto read = read_image_bytes(path, bytes, why);
	if (read == image_load_error::none) return decode(bytes, options, true, image_load_error::io_error);

	image_load_result result;
	result.error = read;
	result.diagnostic = read == image_load_error::io_error ? std::format("The image file could not be read: {}", why)
	                                                       : why;
	return finish(std::move(result));
}

std::optional<platform::image_probe> platform::probe_image_file(const core::file_path& path)
{
	const auto name = to_file_system_path(path);
	const auto fd = ::open(name.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0) return {};

	const std::unique_ptr<FILE, file_closer> file(::fdopen(fd, "rb"));
	if (!file)
	{
		::close(fd);
		return {};
	}

	// Enough for a PNG's or a BMP's header, and to know a JPEG, whose header libjpeg reads from the file as far as it
	// runs.
	std::array<uint8_t, 256> start{};
	const std::span<const uint8_t> bytes(start.data(), std::fread(start.data(), 1, start.size(), file.get()));
	if (kind_of(bytes) != image_kind::jpeg) return probe_of(header_of(bytes));

#if LIBDESKTOP_USE_LIBJPEG
	if (std::fseek(file.get(), 0, SEEK_SET) != 0) return {};

	jpeg_reader reader;
	if (!reader.read_header(file.get())) return {};
	return probe_of(reader.header());
#else
	std::vector<uint8_t> all;
	std::string why;
	if (read_image_bytes(path, all, why) != image_load_error::none) return {};
	return probe_of(header_of(all));
#endif
}

core::surface_ptr platform::load_image_memory(const std::span<const uint8_t> data)
{
	if (data.empty() || data.size() > UINT_MAX) return {};
	return decode(data, {}, false, image_load_error::invalid_data).image;
}

platform::image_load_result platform::load_image_memory(const std::span<const uint8_t> data,
                                                        const platform::image_load_options& options)
{
	if (!data.empty() && data.size() <= UINT_MAX) return decode(data, options, true, image_load_error::invalid_data);

	image_load_result result;
	result.error = data.empty() ? image_load_error::invalid_data : image_load_error::too_large;
	return finish(std::move(result));
}

std::optional<platform::image_probe> platform::probe_image_memory(const std::span<const uint8_t> data)
{
	if (data.empty() || data.size() > UINT_MAX) return {};
	return probe_of(header_of(data));
}

platform::image_load_result platform::load_compound_preview(const std::span<const uint8_t>,
                                                            const platform::image_load_options&)
{
	image_load_result result;
	result.error = image_load_error::unavailable;
	result.diagnostic = "Compound-document previews are not available on this platform.";
	return result;
}

// The extensions WIC gives the same three decoders, so an application offers the files it would on Windows.
std::vector<std::string> platform::installed_image_extensions()
{
	std::vector<std::string> result{".bmp", ".dib", ".exif", ".jfif", ".jpe", ".jpeg", ".jpg", ".rle"};
	if (png_decodes()) result.emplace_back(".png");
	std::ranges::sort(result);
	return result;
}

std::vector<uint8_t> platform::encode_png(const core::surface_view& image)
{
	if (!image.pixels || image.width <= 0 || image.height <= 0 || !core::is_packed(image.format) || image.stride <= 0 ||
	    image.stride > INT_MAX)
	{
		core::log(__FUNCTION__, "Only a packed surface is encoded as PNG");
		return {};
	}

	// SDL writes the pixels as they lie in memory, blue first, which is the surface's own order; BGRX for one whose
	// fourth byte is padding.
	const auto format = image.format == core::pixel_format::bgrx8 ? SDL_PIXELFORMAT_BGRX32 : SDL_PIXELFORMAT_BGRA32;
	auto* const surface = SDL_CreateSurfaceFrom(image.width, image.height, format, const_cast<uint8_t*>(image.pixels),
	                                            static_cast<int>(image.stride));
	auto* const stream = surface ? SDL_IOFromDynamicMem() : nullptr;
	const core::scope_exit release([surface, stream]
	{
		if (stream) SDL_CloseIO(stream);
		if (surface) SDL_DestroySurface(surface);
	});

	std::vector<uint8_t> result;

	if (stream && SDL_SavePNG_IO(surface, stream, false))
	{
		const auto* const bytes = static_cast<const uint8_t*>(
			SDL_GetPointerProperty(SDL_GetIOProperties(stream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));
		const auto size = SDL_TellIO(stream);
		if (bytes && size > 0) result.assign(bytes, bytes + size);
	}

	if (result.empty()) core::log(__FUNCTION__, std::format("SDL could not encode the PNG: {}", SDL_GetError()));
	return result;
}
