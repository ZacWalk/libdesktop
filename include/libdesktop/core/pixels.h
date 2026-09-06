// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Pixel formats, surfaces, images, colours, and pixel operations.

#pragma once

#include "libdesktop/core/geometry.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <format>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace core
{
	using namespace std::literals;

	class context;
	class surface;
	using surface_ptr = std::shared_ptr<surface>;
	using const_surface_ptr = std::shared_ptr<const surface>;

	// How pixels lie in memory, numbered as libfiles and libmug number their pixel formats, so a view's format
	// crosses between them with a cast (view_as).
	enum class pixel_format : uint8_t
	{
		// Four bytes a pixel: blue, green, red, then a byte that carries no colour - Direct3D's B8G8R8X8. A pixel read
		// as a uint32_t is 0x00RRGGBB.
		bgrx8 = 0,
		// Planar 4:2:0 YCbCr: rows of luma, then a row of interleaved Cb and Cr for every two of them.
		nv12 = 1,
		// Four bytes a pixel: blue, green, red and straight alpha - Direct3D's B8G8R8A8. A pixel read as a uint32_t is
		// 0xAARRGGBB.
		bgra8 = 2,
		// Sixteen bits a channel, for a picture with more precision than a byte holds: red, green, blue and
		// a fourth channel in that memory order, as Direct3D's R16G16B16A16 and the codecs' 16-bit RGBA
		// store them. rgbx16 is opaque, its fourth channel always 65535; rgba16's is straight alpha.
		rgbx16 = 3,
		rgba16 = 4,
		// 5 is libfiles' and libmug's gray8, one plane of luma, which no surface holds.
		// nv12 at ten bits a sample, each in the high bits of sixteen.
		p010 = 6,
		// No pixels: an empty surface's, and a format no surface holds.
		none = 255,
	};

	// True when one pixel is four contiguous bytes, so a software reader may walk the surface as
	// colour values. NV12 and P010 are planar: their luma plane read as packed pixels is grey and
	// tiles, which is a defect that looks like a bad projection rather than like a wrong format.
	constexpr bool is_packed(const pixel_format format) noexcept
	{
		return format == pixel_format::bgrx8 || format == pixel_format::bgra8;
	}

	// True when one pixel is four 16-bit channels, red first.
	constexpr bool is_wide(const pixel_format format) noexcept
	{
		return format == pixel_format::rgbx16 || format == pixel_format::rgba16;
	}

	// True when the fourth channel is alpha rather than padding.
	constexpr bool has_alpha(const pixel_format format) noexcept
	{
		return format == pixel_format::bgra8 || format == pixel_format::rgba16;
	}

	// The bytes one pixel of a packed or wide format takes; for a planar one, its luma sample's.
	constexpr int bytes_per_pixel(const pixel_format format) noexcept
	{
		switch (format)
		{
		case pixel_format::nv12: return 1;
		case pixel_format::p010: return 2;
		case pixel_format::rgbx16:
		case pixel_format::rgba16: return 8;
		default: return 4;
		}
	}

	// The format at the other precision: a byte a channel for a wide one, sixteen bits for a packed one,
	// keeping whether the fourth channel is alpha.
	constexpr pixel_format wide_format(const pixel_format format) noexcept
	{
		return has_alpha(format) ? pixel_format::rgba16 : pixel_format::rgbx16;
	}

	constexpr pixel_format packed_format(const pixel_format format) noexcept
	{
		return has_alpha(format) ? pixel_format::bgra8 : pixel_format::bgrx8;
	}
	// Selects the YUV->RGB conversion applied to NV12/P010 textures. A single value
	// encodes both the colour matrix (BT.601/709/2020) and the signal range: the
	// *_limited variants are the usual video ranges (Y 16-235), rec601_full is
	// JPEG/JFIF (Y 0-255). See compute_yuv_matrix().
	enum class color_space : uint8_t
	{
		rec601_limited,
		rec601_full,
		rec709_limited,
		rec709_full,
		rec2020_limited,
		rec2020_full,
	};

	// Where a 4:2:0 picture's chroma samples lie against its luma, as H.273 names the sitings: across,
	// with every other luma column (left) or between two; down, with the upper (top) or lower (bottom) row
	// of each pair, or between them. Most video is left-sited; JPEG, WebP and MPEG-1 centre their chroma.
	enum class chroma_siting : uint8_t
	{
		center,
		left,
		top_left,
		top,
		bottom_left,
		bottom,
	};

	// What a sampler adds, in luma pixels, to a position on the luma plane to read a half-size chroma plane
	// at the same place. A sampler takes each chroma sample to lie between two luma pixels, so chroma sited
	// with a luma column or row lies half a pixel from where it is read.
	constexpr float chroma_shift_x(const chroma_siting siting) noexcept
	{
		return siting == chroma_siting::left || siting == chroma_siting::top_left ||
		               siting == chroma_siting::bottom_left
		           ? 0.5f
		           : 0.0f;
	}

	constexpr float chroma_shift_y(const chroma_siting siting) noexcept
	{
		if (siting == chroma_siting::top_left || siting == chroma_siting::top) return 0.5f;
		if (siting == chroma_siting::bottom_left || siting == chroma_siting::bottom) return -0.5f;
		return 0.0f;
	}

	// Affine YUV->RGB transform: a 3x3 matrix plus a bias column, stored row-major.
	struct yuv_rgb_matrix
	{
		float m[12];
	};

	// Builds the transform for the requested colour space and range, so one matrix handles
	// BT.601/709/2020 and limited/full range. Both draw backends share it: the D3D11 path
	// feeds it to the yuv_params constant buffer, the software path applies it per pixel.
	// The limited-range BT.601 case reproduces the previously hard-coded coefficients.
	inline yuv_rgb_matrix compute_yuv_matrix(const color_space cs, const bool is_p010 = false) noexcept
	{
		double kr, kb;
		bool full;

		switch (cs)
		{
		case color_space::rec709_limited:
			kr = 0.2126;
			kb = 0.0722;
			full = false;
			break;
		case color_space::rec709_full:
			kr = 0.2126;
			kb = 0.0722;
			full = true;
			break;
		case color_space::rec2020_limited:
			kr = 0.2627;
			kb = 0.0593;
			full = false;
			break;
		case color_space::rec2020_full:
			kr = 0.2627;
			kb = 0.0593;
			full = true;
			break;
		case color_space::rec601_full:
			kr = 0.299;
			kb = 0.114;
			full = true;
			break;
		case color_space::rec601_limited:
		default:
			kr = 0.299;
			kb = 0.114;
			full = false;
			break;
		}

		const double kg = 1.0 - kr - kb;
		const double vr = 2.0 * (1.0 - kr);
		const double ug = -2.0 * kb * (1.0 - kb) / kg;
		const double vg = -2.0 * kr * (1.0 - kr) / kg;
		const double ub = 2.0 * (1.0 - kb);

		const double y_scale = full ? 1.0 : (255.0 / 219.0);
		const double y_off = full ? 0.0 : (16.0 / 255.0);
		const double c_scale = full ? 1.0 : (255.0 / 224.0);
		constexpr double c_off = 0.5;

		const double a = y_scale;
		const double ay = -y_scale * y_off;

		yuv_rgb_matrix r{};
		// R = a*Y + (vr*c_scale)*V + bias
		r.m[0] = static_cast<float>(a);
		r.m[1] = 0.0f;
		r.m[2] = static_cast<float>(vr * c_scale);
		r.m[3] = static_cast<float>(ay - vr * c_scale * c_off);
		// G = a*Y + (ug*c_scale)*U + (vg*c_scale)*V + bias
		r.m[4] = static_cast<float>(a);
		r.m[5] = static_cast<float>(ug * c_scale);
		r.m[6] = static_cast<float>(vg * c_scale);
		r.m[7] = static_cast<float>(ay - (ug + vg) * c_scale * c_off);
		// B = a*Y + (ub*c_scale)*U + bias
		r.m[8] = static_cast<float>(a);
		r.m[9] = static_cast<float>(ub * c_scale);
		r.m[10] = 0.0f;
		r.m[11] = static_cast<float>(ay - ub * c_scale * c_off);

		// P010 stores its 10 significant bits at the top of each 16 bit word, so a R16_UNORM /
		// R16G16_UNORM view returns code * 64 / 65535 where the coefficients above expect
		// code / 1023 - every sample arrives 0.096% low. The transform is affine, so the
		// correction is a scale of the three sample columns; the bias column stays put.
		// Callers that already normalise by 65472 must leave is_p010 false.
		if (is_p010)
		{
			constexpr auto p010_scale = static_cast<float>(65535.0 / 65472.0);

			for (auto row = 0; row < 3; ++row)
			{
				r.m[row * 4 + 0] *= p010_scale;
				r.m[row * 4 + 1] *= p010_scale;
				r.m[row * 4 + 2] *= p010_scale;
			}
		}

		return r;
	}

	enum class orientation : uint8_t
	{
		none = 0,
		top_left = 1,
		top_right,
		bottom_right,
		bottom_left,
		left_top,
		right_top,
		right_bottom,
		left_bottom
	};

	constexpr bool flips_xy(const orientation o) noexcept
	{
		return o == orientation::left_top || o == orientation::right_top || o == orientation::right_bottom ||
		       o == orientation::left_bottom;
	}

	constexpr bool is_inverted(const orientation o) noexcept
	{
		return o == orientation::top_right || o == orientation::bottom_right || o == orientation::right_top ||
		       o == orientation::right_bottom;
	}

	constexpr simple_transform to_simple_transform(const orientation orientation) noexcept
	{
		switch (orientation)
		{
		case orientation::top_left: return core::simple_transform::none;
		case orientation::top_right: return core::simple_transform::flip_h;
		case orientation::bottom_right: return core::simple_transform::rot_180;
		case orientation::bottom_left: return core::simple_transform::flip_v;
		case orientation::left_top: return core::simple_transform::transpose;
		case orientation::right_top: return core::simple_transform::rot_270;
		case orientation::right_bottom: return core::simple_transform::transverse;
		case orientation::left_bottom: return core::simple_transform::rot_90;
		default: break;
		}

		return core::simple_transform::none;
	};

	constexpr simple_transform to_simple_transform_inv(const orientation orientation) noexcept
	{
		switch (orientation)
		{
		case orientation::top_left: return core::simple_transform::none;
		case orientation::top_right: return core::simple_transform::flip_h;
		case orientation::bottom_right: return core::simple_transform::rot_180;
		case orientation::bottom_left: return core::simple_transform::flip_v;
		case orientation::left_top: return core::simple_transform::transpose;
		case orientation::right_top: return core::simple_transform::rot_90;
		case orientation::right_bottom: return core::simple_transform::transverse;
		case orientation::left_bottom: return core::simple_transform::rot_270;
		default: break;
		}

		return core::simple_transform::none;
	};

	sizei scale_dimensions(sizei dims, int limit, bool dont_scale_up = false) noexcept;
	sizei scale_dimensions(sizei dims, sizei limit, bool dont_scale_up = false) noexcept;
	recti scale_dimensions(sizei dims, recti limit, bool dont_scale_up = false) noexcept;

	// Area-average reduction, allocating dst. Handles the packed 32 bit formats, the wide 64 bit ones and NV12,
	// whose two planes reduce independently. Answers false for anything that is not a pure reduction of one of
	// those, which is the caller's cue to keep using swscale.
	bool area_downscale(const const_surface_ptr& src, surface_ptr& dst, sizei dst_extent);

	// Same, pinned to the SSE2 baseline. Only a test uses this, to prove the wider path agrees on a
	// machine that would otherwise exercise just one of the two.
	bool area_downscale_baseline(const const_surface_ptr& src, surface_ptr& dst, sizei dst_extent);

	// Separable bilinear resize of a packed or wide surface, allocating dst. For the cases
	// area_downscale refuses - an enlargement, or one axis growing while the other shrinks. A pure
	// reduction belongs to area_downscale, which is both cheaper and correct for it.
	bool bilinear_resize(const const_surface_ptr& src, surface_ptr& dst, sizei dst_extent);

	// The picture at a byte a channel, each 16-bit channel rounded to the nearest level; a packed surface
	// comes back as it is. Null for a planar one.
	const_surface_ptr to_8_bit(const const_surface_ptr& src);
	// The picture at sixteen bits a channel, each byte widened exactly; a wide surface comes back as it is.
	// Null for a planar one.
	const_surface_ptr to_16_bit(const const_surface_ptr& src);

	////////////////////////////////////////////////////////////////////////////////////
	// Pixels Conversions

	using color32 = uint32_t;

	constexpr color32 rgb(const uint32_t r, const uint32_t g, const uint32_t b) noexcept
	{
		return r | g << 8 | b << 16;
	};

	constexpr color32 rgba(const uint32_t r, const uint32_t g, const uint32_t b, const uint32_t a = 255) noexcept
	{
		return r | g << 8 | b << 16 | a << 24;
	};

	constexpr color32 saturate_rgba(const int r, const int g, const int b, const int a) noexcept
	{
		return core::byte_clamp(r) | core::byte_clamp(g) << 8 | core::byte_clamp(b) << 16 | core::byte_clamp(a) << 24;
	};

	constexpr color32 saturate_rgba(const uint32_t r, const uint32_t g, const uint32_t b, const uint32_t a) noexcept
	{
		return core::byte_clamp(r) | core::byte_clamp(g) << 8 | core::byte_clamp(b) << 16 | core::byte_clamp(a) << 24;
	};

	constexpr color32 saturate_rgba(const float r, const float g, const float b, const float a) noexcept
	{
		const auto rr = static_cast<int>(r * 255.f);
		const auto gg = static_cast<int>(g * 255.f);
		const auto bb = static_cast<int>(b * 255.f);
		const auto aa = static_cast<int>(a * 255.f);
		return saturate_rgba(rr, gg, bb, aa);
	};

	constexpr color32 saturate_rgba(const double r, const double g, const double b, const double a) noexcept
	{
		const auto rr = static_cast<int>(r * 255.0);
		const auto gg = static_cast<int>(g * 255.0);
		const auto bb = static_cast<int>(b * 255.0);
		const auto aa = static_cast<int>(a * 255.0);
		return saturate_rgba(rr, gg, bb, aa);
	};

	constexpr uint32_t get_a(const color32 c) noexcept
	{
		return 0xffu & c >> 24;
	}

	constexpr uint32_t get_r(const color32 c) noexcept
	{
		return 0xffu & c;
	}

	constexpr uint32_t get_g(const color32 c) noexcept
	{
		return 0xffu & c >> 8;
	}

	constexpr uint32_t get_b(const color32 c) noexcept
	{
		return 0xffu & c >> 16;
	}

	// Selects the scalar or explicitly requested SIMD implementation of the BGRA row operations.
	// Automatic dispatch uses the SSE2 baseline and checks core::has_avx2() before entering AVX2 code.
	enum class pixel_backend
	{
		automatic,
		scalar,
		sse2,
		avx2
	};

	bool has_sse2() noexcept;

	void blend_constant_bgra(std::span<uint32_t> pixels, color32 foreground,
	                         pixel_backend backend = pixel_backend::automatic);

	// Fraction is in [0, 256]. An out-of-range value throws std::invalid_argument. Source rows are
	// clipped to the destination length, and destination elements beyond that prefix are untouched.
	void interpolate_bgra(std::span<const uint32_t> first, std::span<const uint32_t> second,
	                      std::span<uint32_t> destination, uint16_t fraction,
	                      pixel_backend backend = pixel_backend::automatic);

	constexpr color32 darken(const color32 c, const float ff) noexcept
	{
		const auto rr = static_cast<float>(get_r(c)) / 255.0f;
		const auto gg = static_cast<float>(get_g(c)) / 255.0f;
		const auto bb = static_cast<float>(get_b(c)) / 255.0f;
		const auto aa = static_cast<float>(get_a(c)) / 255.0f;

		return saturate_rgba(rr - rr * ff, gg - gg * ff, bb - bb * ff, aa);
	}

	constexpr color32 lighten(const color32 c, const float ff) noexcept
	{
		const auto rr = static_cast<float>(get_r(c)) / 255.0f;
		const auto gg = static_cast<float>(get_g(c)) / 255.0f;
		const auto bb = static_cast<float>(get_b(c)) / 255.0f;
		const auto aa = static_cast<float>(get_a(c)) / 255.0f;

		return saturate_rgba(rr + rr * ff, gg + gg * ff, bb + bb * ff, aa);
	}

	constexpr color32 emphasize(const color32 c, const float ff = 0.22f) noexcept
	{
		const bool is_bright = get_b(c) > 0x80 || get_g(c) > 0x80 || get_r(c) > 0x80;
		return is_bright ? darken(c, ff) : lighten(c, ff);
	}

	constexpr color32 abgr(const color32 c, const uint32_t a = 0xFF) noexcept
	{
		return ((c >> 16) & 0xFF) | ((c << 16) & 0xFF0000) | (c & 0x0000FF00) | (static_cast<uint32_t>(a) << 24);
	}

	constexpr color32 bgr(const color32 c) noexcept
	{
		return ((c >> 16) & 0xFF) | ((c << 16) & 0xFF0000) | (c & 0x0000FF00);
	}

	constexpr color32 average(const color32 c1, const color32 c2) noexcept
	{
		return rgba((get_r(c1) + get_r(c2)) / 2, (get_g(c1) + get_g(c2)) / 2, (get_b(c1) + get_b(c2)) / 2,
		            (get_a(c1) + get_a(c2)) / 2);
	}

	constexpr uint32_t ilerp(const uint32_t a, const uint32_t b, const int t)
	{
		if (t < 0) return a;
		if (t > 255) return b;
		const auto tu = static_cast<uint32_t>(t);
		const auto c16 = a * (255u - tu) + b * tu;
		return c16 >> 8;
	}

	constexpr color32 lerp(const color32 c1, const color32 c2, const int t) noexcept
	{
		return saturate_rgba(ilerp(get_r(c1), get_r(c2), t), ilerp(get_g(c1), get_g(c2), t),
		                     ilerp(get_b(c1), get_b(c2), t), ilerp(get_a(c1), get_a(c2), t));
	}

	inline color32 lerp(const color32 c1, const color32 c2, const float t) noexcept
	{
		return lerp(c1, c2, core::round(t * 255.0f));
	}

	inline color32 lerp(const color32 c1, const color32 c2, const double t) noexcept
	{
		return lerp(c1, c2, core::round(t * 255.0));
	}

	int calc_scale_down_factor(sizei sizeIn, sizei sizeOut) noexcept;

	constexpr int calc_stride(const int cx, const int bytes_per_pixel) noexcept
	{
		if (cx <= 0 || bytes_per_pixel <= 0) return 0;
		const auto bytes = static_cast<int64_t>(cx) * bytes_per_pixel + 15;
		if (bytes > std::numeric_limits<int>::max()) return 0;
		return static_cast<int>(bytes & ~int64_t{15});
	}

	inline double calc_mega_pixels(const double x, const double y) noexcept
	{
		return x * y / core::one_mega_pixel;
	}

	class histogram final : public core::no_copy
	{
	public:
		histogram() noexcept { clear(); }

		static constexpr int max_value = 0x100;
		static constexpr int alloc_size = sizeof(int) * max_value;

		histogram& operator=(const histogram& other) noexcept
		{
			if (this == &other) return *this;
			_max = other._max;
			std::memcpy(_r, other._r, alloc_size);
			std::memcpy(_g, other._g, alloc_size);
			std::memcpy(_b, other._b, alloc_size);

			return *this;
		}

		void clear() noexcept
		{
			_max = 0;
			memset(_r, 0, alloc_size);
			memset(_g, 0, alloc_size);
			memset(_b, 0, alloc_size);
		}

		int _r[max_value];
		int _g[max_value];
		int _b[max_value];
		int _max;
	};

	enum class pixel_difference_result
	{
		unknown,
		equal,
		not_equal
	};

	// The colour transform that shows an HDR picture - PQ or HLG, BT.2020 - as the BT.709 SDR picture
	// an SDR display can show, sampled on a cube of R'G'B' signal. It is applied to what the YUV matrix
	// produces: by the GPU as a 3D texture, and by the CPU with the same trilinear arithmetic, so both
	// backends draw the same picture.
	struct tone_map_lut
	{
		int size = 0;
		// size^3 RGBA samples of 16 bits each. Red varies fastest, then green, then blue.
		std::vector<uint16_t> rgba;

		// A row of R'G'B' signal, three 16-bit samples a pixel, through the cube as a trilinear texture
		// sample takes it - 0 and 65535 land on the end samples' centres - into pixels as a packed RGB
		// surface stores them, blue in the low byte. Uses SIMD where the build has it.
		void apply(const uint16_t* rgb48, size_t pixels, color32* out) const;
		// The same arithmetic without SIMD, as other architectures run it; kept callable so the two can
		// be compared.
		void apply_baseline(const uint16_t* rgb48, size_t pixels, color32* out) const;
	};

	using tone_map_lut_ptr = std::shared_ptr<const tone_map_lut>;

	// A surface's pixels as a reader that does not know core::surface takes them - a codec, a detector: rows stride
	// bytes apart, a planar picture's chroma plane after its luma rows. Its layout fields match the sibling image
	// views for view_as and view_of. The desktop view can also carry a planar colour description. It borrows the
	// memory it names, which must outlive it.
	struct surface_view
	{
		const uint8_t* pixels = nullptr;
		// Bytes from one row to the next - of luma, for a planar picture.
		std::ptrdiff_t stride = 0;
		int width = 0;
		int height = 0;
		pixel_format format = pixel_format::none;
		// NV12 and P010: samples coded at video's limited range rather than full range, as the colour space says.
		bool limited_range = false;
		core::orientation orientation = core::orientation::top_left;
		// NV12 and P010: the chroma plane, half as many rows of interleaved Cb and Cr, chroma_stride bytes apart.
		// Null for a packed or wide picture, and where the plane follows the luma rows at their stride.
		const uint8_t* chroma = nullptr;
		std::ptrdiff_t chroma_stride = 0;
		// If not supplied, planar pixels use BT.601 in the range above.
		std::optional<core::color_space> yuv_space{};
		core::chroma_siting siting = core::chroma_siting::center;
	};

	// A view of surface_view's shape - libfiles' and libmug's image_view - with its members under the same names, its
	// format and orientation numbered alike.
	template <class View>
	concept view_shaped = requires(View v) {
		v.pixels;
		v.stride;
		v.width;
		v.height;
		v.format;
		v.limited_range;
		v.orientation;
		v.chroma;
		v.chroma_stride;
	};

	namespace detail
	{
		template <class FormatEnum, class OrientationType> consteval void check_view_enums() noexcept
		{
			if constexpr (std::is_enum_v<FormatEnum>)
			{
				if constexpr (requires { FormatEnum::bgrx8; })
					static_assert(std::to_underlying(FormatEnum::bgrx8) == std::to_underlying(pixel_format::bgrx8));
				if constexpr (requires { FormatEnum::nv12; })
					static_assert(std::to_underlying(FormatEnum::nv12) == std::to_underlying(pixel_format::nv12));
				if constexpr (requires { FormatEnum::bgra8; })
					static_assert(std::to_underlying(FormatEnum::bgra8) == std::to_underlying(pixel_format::bgra8));
				if constexpr (requires { FormatEnum::rgbx16; })
					static_assert(std::to_underlying(FormatEnum::rgbx16) == std::to_underlying(pixel_format::rgbx16));
				if constexpr (requires { FormatEnum::rgba16; })
					static_assert(std::to_underlying(FormatEnum::rgba16) == std::to_underlying(pixel_format::rgba16));
				if constexpr (requires { FormatEnum::p010; })
					static_assert(std::to_underlying(FormatEnum::p010) == std::to_underlying(pixel_format::p010));
			}
			if constexpr (std::is_enum_v<OrientationType>)
			{
				if constexpr (requires { OrientationType::top_left; })
					static_assert(std::to_underlying(OrientationType::top_left) ==
					              std::to_underlying(orientation::top_left));
				if constexpr (requires { OrientationType::top_right; })
					static_assert(std::to_underlying(OrientationType::top_right) ==
					              std::to_underlying(orientation::top_right));
				if constexpr (requires { OrientationType::bottom_right; })
					static_assert(std::to_underlying(OrientationType::bottom_right) ==
					              std::to_underlying(orientation::bottom_right));
				if constexpr (requires { OrientationType::bottom_left; })
					static_assert(std::to_underlying(OrientationType::bottom_left) ==
					              std::to_underlying(orientation::bottom_left));
				if constexpr (requires { OrientationType::left_top; })
					static_assert(std::to_underlying(OrientationType::left_top) ==
					              std::to_underlying(orientation::left_top));
				if constexpr (requires { OrientationType::right_top; })
					static_assert(std::to_underlying(OrientationType::right_top) ==
					              std::to_underlying(orientation::right_top));
				if constexpr (requires { OrientationType::right_bottom; })
					static_assert(std::to_underlying(OrientationType::right_bottom) ==
					              std::to_underlying(orientation::right_bottom));
				if constexpr (requires { OrientationType::left_bottom; })
					static_assert(std::to_underlying(OrientationType::left_bottom) ==
					              std::to_underlying(orientation::left_bottom));
			}
		}
	}

	// A view as another library's view of the same shape - libfiles::image_view for its encoders, libmug::image_view
	// for its detector - member by member, the format and the orientation cast (verified at compile time for every
	// overlapping enumerator). Their planar views assume BT.601: a different matrix returns an empty view rather than
	// silently relabeling it.
	template <view_shaped View> constexpr View view_as(const surface_view& v) noexcept
	{
		if constexpr (std::is_same_v<View, surface_view>) return v;
		detail::check_view_enums<decltype(View::format), decltype(View::orientation)>();
		if ((v.format == pixel_format::nv12 || v.format == pixel_format::p010) && v.yuv_space &&
		    *v.yuv_space != color_space::rec601_limited && *v.yuv_space != color_space::rec601_full)
			return {};
		View result{};
		result.pixels = v.pixels;
		result.stride = v.stride;
		result.width = v.width;
		result.height = v.height;
		result.format = static_cast<decltype(result.format)>(v.format);
		result.limited_range = v.yuv_space ? *v.yuv_space == color_space::rec601_limited : v.limited_range;
		result.orientation = static_cast<decltype(result.orientation)>(v.orientation);
		result.chroma = v.chroma;
		result.chroma_stride = v.chroma_stride;
		return result;
	}

	// Another library's view as a surface_view - rows libfiles decoded, a frame a codec wrote - for surface::assign to
	// copy. A format no surface holds, gray8, keeps its number, which assign refuses.
	template <view_shaped View> constexpr surface_view view_of(const View& v) noexcept
	{
		if constexpr (std::is_same_v<View, surface_view>) return v;
		detail::check_view_enums<decltype(View::format), decltype(View::orientation)>();
		surface_view result;
		result.pixels = v.pixels;
		result.stride = v.stride;
		result.width = v.width;
		result.height = v.height;
		result.format = static_cast<pixel_format>(v.format);
		result.limited_range = v.limited_range;
		result.orientation = static_cast<core::orientation>(v.orientation);
		result.chroma = v.chroma;
		result.chroma_stride = v.chroma_stride;
		return result;
	}

	// Rows of packed 32-bit pixels another holds - an emulator's frame, a chart's raster - as a view: bgrx8 is
	// 0x00RRGGBB read as a uint32_t, bgra8 0xAARRGGBB. Rows are width pixels apart unless stride, in bytes, says
	// otherwise.
	inline surface_view packed_view(const uint32_t* pixels, const int width, const int height,
	                                const pixel_format format = pixel_format::bgrx8,
	                                const std::ptrdiff_t stride = 0) noexcept
	{
		surface_view result;
		result.pixels = reinterpret_cast<const uint8_t*>(pixels);
		result.stride = stride > 0 ? stride : static_cast<std::ptrdiff_t>(width) * 4;
		result.width = width;
		result.height = height;
		result.format = format;
		return result;
	}

	class surface final : public std::enable_shared_from_this<surface>
	{
		sizei _dimensions;
		size_t _stride = 0;
		size_t _size = 0;
		double _time = 0.0;
		std::unique_ptr<uint8_t, core::free_delete> _pixels;
		pixel_format _format = pixel_format::none;
		core::orientation _orientation = core::orientation::top_left;
		core::color_space _cs = core::color_space::rec601_limited;
		core::chroma_siting _chroma = core::chroma_siting::center;
		tone_map_lut_ptr _tone_map;

		// Packed and wide surfaces hold pixels a software reader can address one by one. A planar one holds
		// luma rows and then chroma rows, narrower than its pixels would be, so walking it as pixels runs
		// past the end of its block.
		static bool has_addressable_pixels(const pixel_format fmt) noexcept { return is_packed(fmt) || is_wide(fmt); }

	public:
		surface() noexcept = default;
		~surface() noexcept = default;

		surface(const surface&) noexcept = delete;
		surface& operator=(const surface&) noexcept = delete;
		surface(surface&&) noexcept = default;
		surface& operator=(surface&&) noexcept = default;

		void clear()
		{
			_pixels.reset();
			_dimensions.cx = 0;
			_dimensions.cy = 0;
			_size = 0;
			_cs = core::color_space::rec601_limited;
			_chroma = core::chroma_siting::center;
			_tone_map.reset();
			_format = pixel_format::none;
			_time = 0.0;
			_orientation = core::orientation::top_left;
		}

		void make_blank() const { memset(_pixels.get(), 0, _size); }

		size_t size() const { return _size; }

		bool empty() const { return _pixels == nullptr || _dimensions.cx == 0 || _dimensions.cy == 0; }

		const sizei dimensions() const noexcept { return _dimensions; }

		uint32_t width() const noexcept { return _dimensions.cx; }

		uint32_t height() const noexcept { return _dimensions.cy; }

		size_t stride() const noexcept { return _stride; }

		pixel_format format() const noexcept { return _format; }

		double time() const noexcept { return _time; }

		core::orientation orientation() const noexcept { return _orientation; }

		void orientation(const core::orientation ori) noexcept { _orientation = ori; }

		core::color_space color_space() const noexcept { return _cs; }

		void color_space(const core::color_space cs) noexcept { _cs = cs; }

		// NV12 and P010 alone: where their chroma lies. Centred unless set, as JPEG's is.
		core::chroma_siting chroma_siting() const noexcept { return _chroma; }

		void chroma_siting(const core::chroma_siting siting) noexcept { _chroma = siting; }

		// Set only on HDR planes, whose YUV matrix produces a signal an SDR display cannot show as it is.
		const tone_map_lut_ptr& tone_map() const noexcept { return _tone_map; }

		void tone_map(tone_map_lut_ptr lut) noexcept { _tone_map = std::move(lut); }

		uint8_t* pixels() noexcept { return _pixels.get(); }

		const uint8_t* pixels() const noexcept { return _pixels.get(); }

		// The pixels as a surface_view: for NV12 and P010, with the chroma plane that follows the luma rows at their
		// stride, and the range the colour space codes.
		surface_view view() const noexcept
		{
			surface_view v;
			v.pixels = _pixels.get();
			v.stride = static_cast<std::ptrdiff_t>(_stride);
			v.width = _dimensions.cx;
			v.height = _dimensions.cy;
			v.format = _format;
			v.orientation = _orientation;

			if (_pixels && (_format == pixel_format::nv12 || _format == pixel_format::p010))
			{
				v.limited_range = _cs == core::color_space::rec601_limited ||
				                  _cs == core::color_space::rec709_limited || _cs == core::color_space::rec2020_limited;
				v.chroma = _pixels.get() + _stride * static_cast<size_t>(_dimensions.cy);
				v.chroma_stride = v.stride;
				v.yuv_space = _cs;
				v.siting = _chroma;
			}

			return v;
		}

		const uint8_t* pixels_line(const int y) const noexcept
		{
			core::assert_true(y < _dimensions.cy);
			return _pixels.get() + y * _stride;
		}

		uint8_t* pixels_line(const int y) noexcept
		{
			core::assert_true(y < _dimensions.cy);
			return _pixels.get() + y * _stride;
		}

		uint8_t* alloc(const sizei s, const pixel_format fmt, const core::orientation ori = orientation::top_left,
		               const double time = 0.0)
		{
			return alloc(s.cx, s.cy, fmt, ori, time);
		}

		static int calc_bytes_per_pixel(const pixel_format fmt) { return is_wide(fmt) ? 8 : 4; }

		// Copies a picture another holds - an emulator's frame, a chart's raster, rows a decoder wrote - into the
		// surface, allocated to its size and format, with its orientation and planar colour description.
		// False, the surface unchanged, for a view with
		// no pixels, a size of zero, a stride shorter than a row, a planar picture of an odd size, a format no surface
		// holds, or a view of the surface's own pixels.
		bool assign(const surface_view& v);

		uint8_t* alloc(const int cx, const int cy, const pixel_format fmt,
		               const core::orientation ori = orientation::top_left, const double time = 0.0)
		{
			if (cx < 1 || cy < 1)
			{
				core::assert_true(false);
				const auto message = std::format("invalid pixel size {}x{}", cx, cy);
				core::log(__FUNCTION__, message);
				throw app_exception(message);
			}

			// NV12/P010 are planar 4:2:0: a full-resolution luma plane followed by a
			// half-height interleaved chroma plane, so the buffer is 1.5x the luma size.
			const auto is_yuv = fmt == pixel_format::nv12 || fmt == pixel_format::p010;
			const auto bytes_per_luma = bytes_per_pixel(fmt);
			const auto stride = calc_stride(cx, bytes_per_luma);

			if (stride <= 0)
			{
				const auto message = std::format("pixel stride overflow {}x{}", cx, cy);
				core::log(__FUNCTION__, message);
				throw app_exception(message);
			}

			const auto stride_z = static_cast<size_t>(stride);
			const auto cy_z = static_cast<size_t>(cy);
			constexpr auto max_bytes = std::numeric_limits<size_t>::max() - 64_z;
			if (cy_z > max_bytes / stride_z)
			{
				const auto message = std::format("pixel buffer overflow {}x{}", cx, cy);
				core::log(__FUNCTION__, message);
				throw app_exception(message);
			}

			const auto plane = stride_z * cy_z;
			if (is_yuv && plane / 2_z > max_bytes / 3_z)
			{
				const auto message = std::format("pixel buffer overflow {}x{}", cx, cy);
				core::log(__FUNCTION__, message);
				throw app_exception(message);
			}

			_stride = stride_z;
			const auto size = is_yuv ? (plane / 2_z * 3_z) : plane;

			// Allocated again at the size it already has, a surface keeps its block and is written over: at a
			// video frame's size a fresh block is fresh pages to fault in and clear, every frame.
			if (!_pixels || size != _size) _pixels = core::unique_alloc<uint8_t>(size + 64_z);
			_size = size;
			_dimensions.cx = cx;
			_dimensions.cy = cy;
			_format = fmt;
			_time = time;
			_orientation = ori;
			_chroma = core::chroma_siting::center;
			_tone_map.reset();
			return _pixels.get();
		}

		void copy(const surface& s, const recti r)
		{
			if (s.format() == pixel_format::nv12 || s.format() == pixel_format::p010 || r.left < 0 || r.top < 0 ||
			    r.right > s._dimensions.cx || r.bottom > s._dimensions.cy || r.width() < 1 || r.height() < 1)
			{
				throw app_exception("invalid surface crop"s);
			}

			if (!alloc(r.extent(), s.format(), s.orientation(), s.time())) throw std::bad_alloc();

			const ptrdiff_t stride_out = _stride;
			const ptrdiff_t stride_in = s._stride;
			const auto pixel_bytes = static_cast<size_t>(calc_bytes_per_pixel(s.format()));
			const auto copy_bytes = r.width() * pixel_bytes;
			const auto* const p = s._pixels.get() + r.left * pixel_bytes + r.top * stride_in;

			for (int y = 0; y < _dimensions.cy; ++y)
			{
				std::memcpy(_pixels.get() + y * stride_out, p + y * stride_in, copy_bytes);
			}
		}

		// Copies src from s to location. Nothing is drawn unless both surfaces hold addressable pixels of one
		// size and both rectangles lie inside their surfaces.
		void draw(const surface& s, const pointi location, const recti src) const
		{
			if (!has_addressable_pixels(_format) || !has_addressable_pixels(s._format) ||
			    is_wide(_format) != is_wide(s._format) || src.left < 0 || src.top < 0 || src.right > s._dimensions.cx ||
			    src.bottom > s._dimensions.cy || src.width() < 1 || src.height() < 1 || location.x < 0 ||
			    location.y < 0 || static_cast<int64_t>(location.x) + src.width() > _dimensions.cx ||
			    static_cast<int64_t>(location.y) + src.height() > _dimensions.cy)
			{
				return;
			}

			const ptrdiff_t stride_this = _stride;
			const ptrdiff_t stride_src = s._stride;
			const ptrdiff_t pixel_bytes = calc_bytes_per_pixel(_format);
			const size_t copy_bytes_len = static_cast<size_t>(src.width() * pixel_bytes);

			for (int y = 0; y < src.height(); ++y)
			{
				std::memcpy(_pixels.get() + (y + location.y) * stride_this + location.x * pixel_bytes,
				            s._pixels.get() + (y + src.top) * stride_src + src.left * pixel_bytes, copy_bytes_len);
			}
		}

		void swap_rb();
		// An ARGB surface's colours scaled by their alpha, and back: what averaging pixels needs, so the colour a
		// transparent pixel happens to hold does not bleed into its neighbours.
		void premultiply_alpha();
		void unpremultiply_alpha();

		// A wide surface takes and gives the colour as a packed one holds it, blue in the low byte, each
		// channel a byte's worth of its sixteen bits; precise work reads the 16-bit channels directly. A
		// planar surface has no such pixel: it is neither written nor read.
		void set_pixel(const int x, const int y, const color32 c) const
		{
			if (x < 0 || x >= _dimensions.cx || y < 0 || y >= _dimensions.cy) return;
			if (!has_addressable_pixels(_format)) return;

			if (is_wide(_format))
			{
				auto* const p = std::bit_cast<uint16_t*>(_pixels.get() + y * _stride) + x * 4;
				p[0] = static_cast<uint16_t>((0xffu & c >> 16) * 257u);
				p[1] = static_cast<uint16_t>((0xffu & c >> 8) * 257u);
				p[2] = static_cast<uint16_t>((0xffu & c) * 257u);
				p[3] = _format == pixel_format::rgba16 ? static_cast<uint16_t>((0xffu & c >> 24) * 257u) : 0xffffu;
				return;
			}

			auto* const line = std::bit_cast<color32*>(_pixels.get() + y * _stride);
			line[x] = c;
		}

		color32 get_pixel(const int x, const int y) const
		{
			if (x < 0 || x >= _dimensions.cx || y < 0 || y >= _dimensions.cy) return 0;
			if (!has_addressable_pixels(_format)) return 0;

			if (is_wide(_format))
			{
				const auto* const p = std::bit_cast<const uint16_t*>(_pixels.get() + y * _stride) + x * 4;
				const auto to_byte = [](const uint32_t v)
				{
					return (v * 255u + 32767u) / 65535u;
				};
				return to_byte(p[2]) | to_byte(p[1]) << 8 | to_byte(p[0]) << 16 | to_byte(p[3]) << 24;
			}

			const auto* const line = std::bit_cast<const color32*>(_pixels.get() + y * _stride);
			return line[x];
		}

		void clear(color32 clr) const;
		// The packed or wide pixels turned or mirrored as the transform names; null for planar surfaces and
		// for none. The result keeps this surface's orientation tag for the caller to restate.
		surface_ptr transform(simple_transform t) const;

		pixel_difference_result pixel_difference(const const_surface_ptr& image) const;
	};

	inline bool is_empty(const const_surface_ptr& s)
	{
		return s == nullptr || s->empty();
	}

	inline bool is_valid(const const_surface_ptr& s)
	{
		return !is_empty(s);
	}

	class color
	{
	public:
		constexpr static float color_epsilon = 1.0f / 255.0f;

		float r = 0.0f;
		float g = 0.0f;
		float b = 0.0f;
		float a = 0.0f;

		color() = default;

		explicit color(const color32 rgb) :
			r(get_r(rgb) / 255.0f), g(get_g(rgb) / 255.0f), b(get_b(rgb) / 255.0f), a(get_a(rgb) / 255.0f)
		{
		}

		color(const color32 rgb, const float a) :
			r(get_r(rgb) / 255.0f), g(get_g(rgb) / 255.0f), b(get_b(rgb) / 255.0f), a(a)
		{
			core::assert_true(a < 1.1f);
		}

		color(const float xx, const float yy, const float zz, const float ww) : r(xx), g(yy), b(zz), a(ww) {}

		color inverse() const { return {1.0f - r, 1.0f - g, 1.0f - b, a}; }

		color a_min(const float aa) const { return {r, g, b, std::min(a, aa)}; }

		color32 rgb() const { return saturate_rgba(r, g, b, 0.0f); }

		color32 rgba() const { return saturate_rgba(r, g, b, a); }

		color operator-(const color other) const { return {r - other.r, g - other.g, b - other.b, a - other.a}; }

		float abs_sum() const { return std::abs(r) + std::abs(g) + std::abs(b) + std::abs(a); }

		color& operator+=(const color other)
		{
			r += other.r;
			g += other.g;
			b += other.b;
			a += other.a;
			return *this;
		}

		color operator*(const float x) const { return color(r * x, g * x, b * x, a * x); }

		friend bool operator==(const color lhs, const color rhs)
		{
			return core::equiv(lhs.r, rhs.r) && core::equiv(lhs.g, rhs.g) && core::equiv(lhs.b, rhs.b) &&
			       core::equiv(lhs.a, rhs.a);
		}

		friend bool operator!=(const color lhs, const color rhs) { return !(lhs == rhs); }

		void merge(const color other)
		{
			const auto src_a = a;
			const auto dst_a = other.a;
			const auto dst_contribution = (1.0f - src_a) * dst_a;
			const auto out_a = src_a + dst_contribution;

			if (out_a <= 0.0f)
			{
				r = g = b = a = 0.0f;
				return;
			}

			r = (r * src_a + other.r * dst_contribution) / out_a;
			g = (g * src_a + other.g * dst_contribution) / out_a;
			b = (b * src_a + other.b * dst_contribution) / out_a;
			a = out_a;
		}

		static constexpr float sat_f(const float x) { return std::clamp(x, 0.0f, 1.0f); }

		color scale(const float x) const { return {sat_f(r * x), sat_f(g * x), sat_f(b * x), a}; }

		color average(const color other) const
		{
			return {
				(r + other.r) / 2.0f,
				(g + other.g) / 2.0f,
				(b + other.b) / 2.0f,
				(a + other.a) / 2.0f,
			};
		}

		static float femphasize(const float f) { return (f - 0.5f) * 0.9f + 0.5f; }

		color emphasize() const { return color(femphasize(r), femphasize(g), femphasize(b), a); }

		color emphasize(const bool can_emphasize) const
		{
			return can_emphasize ? color(femphasize(r), femphasize(g), femphasize(b), a) : *this;
		}

		static color from_a(const float a)
		{
			core::assert_true(a < 1.1f);
			return {1.0f, 1.0f, 1.0f, a};
		}

		color aa(const float alpha) const
		{
			core::assert_true(alpha < 1.1f);
			return {r, g, b, alpha};
		}
	};

	// Convenience overload for callers that keep colours in the draw layer's floating-point form.
	void blend_constant_bgra(std::span<uint32_t> pixels, const color& foreground,
	                         pixel_backend backend = pixel_backend::automatic);

	inline bool is_alpha_zero(const float x)
	{
		return fabs(x) <= color::color_epsilon;
	}
	constexpr std::string_view to_string(const pixel_format format)
	{
		switch (format)
		{
		case pixel_format::bgra8: return "ARGB";
		case pixel_format::p010: return "p010";
		case pixel_format::nv12: return "NV12";
		case pixel_format::bgrx8: return "RGB";
		case pixel_format::rgbx16: return "RGBX16";
		case pixel_format::rgba16: return "RGBA16";
		default: break;
		}

		return "?";
	}
}
