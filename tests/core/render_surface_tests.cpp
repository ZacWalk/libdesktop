// libdesktop-core's pixel surface and SIMD tests.

#include "libdesktop/core.h"
#include "test.h"

using namespace std::literals;

static void should_unpremultiply_surface_alpha()
{
	core::surface surface;
	assert_equal(true, surface.alloc(3, 1, core::pixel_format::bgra8) != nullptr, "alpha fixture allocated");
	surface.set_pixel(0, 0, 0x80402010u);
	surface.set_pixel(1, 0, 0x00112233u);
	surface.set_pixel(2, 0, 0xff336699u);
	surface.unpremultiply_alpha();
	assert_equal(0x80804020u, surface.get_pixel(0, 0), "associated channels are divided by alpha");
	assert_equal(0u, surface.get_pixel(1, 0), "transparent pixels have defined zero colors");
	assert_equal(0xff336699u, surface.get_pixel(2, 0), "opaque pixels are unchanged");
}

// A planar surface holds luma rows and then chroma rows, narrower than four-byte pixels would be. Walked as
// pixels, a short one ran off the end of its block; the accessors that walk pixels now leave it alone, and
// a comparison reads each plane as it is stored.
static void should_leave_planar_surfaces_to_planar_readers()
{
	const auto planar = std::make_shared<core::surface>();
	assert_equal(true, planar->alloc(64, 2, core::pixel_format::nv12) != nullptr, "a short NV12 surface is allocated");
	planar->make_blank();

	planar->clear(0xffffffffu);
	planar->set_pixel(63, 1, 0xffffffffu);
	const auto* const bytes = planar->pixels();
	assert_equal(true, std::all_of(bytes, bytes + planar->size(), [](const uint8_t b) { return b == 0; }),
	             "clear and set_pixel do not write it");
	assert_equal(0u, planar->get_pixel(63, 1), "and get_pixel reads nothing from it");

	const auto copy = std::make_shared<core::surface>();
	assert_equal(true, copy->alloc(64, 2, core::pixel_format::nv12) != nullptr, "a second one is allocated");
	copy->make_blank();
	assert_equal(true, planar->pixel_difference(copy) == core::pixel_difference_result::equal,
	             "two blank pictures are equal");

	copy->pixels()[copy->stride() * 2] = 1;
	assert_equal(true, planar->pixel_difference(copy) == core::pixel_difference_result::not_equal,
	             "a chroma sample tells them apart");

	const auto packed = std::make_shared<core::surface>();
	assert_equal(true, packed->alloc(64, 2, core::pixel_format::bgrx8) != nullptr, "a packed surface is allocated");
	assert_equal(true, planar->pixel_difference(packed) == core::pixel_difference_result::unknown,
	             "a packed picture cannot be compared with a planar one");
	assert_equal(true, planar->pixel_difference(nullptr) == core::pixel_difference_result::unknown,
	             "nor can no picture");
}

// A draw copies whole rows with no clipping, so one that would run past either surface draws nothing.
static void should_draw_only_inside_both_surfaces()
{
	core::surface target;
	assert_equal(true, target.alloc(4, 4, core::pixel_format::bgrx8) != nullptr, "the target is allocated");
	target.clear(0u);

	core::surface source;
	assert_equal(true, source.alloc(2, 2, core::pixel_format::bgrx8) != nullptr, "the source is allocated");
	source.clear(0xff00ff00u);

	target.draw(source, {3, 3}, {0, 0, 2, 2});
	assert_equal(0u, target.get_pixel(3, 3), "a draw past the target's edge draws nothing");

	target.draw(source, {0, 0}, {1, 1, 3, 3});
	assert_equal(0u, target.get_pixel(0, 0), "nor does one from past the source's");

	core::surface planar;
	assert_equal(true, planar.alloc(2, 2, core::pixel_format::nv12) != nullptr, "a planar source is allocated");
	target.draw(planar, {0, 0}, {0, 0, 2, 2});
	assert_equal(0u, target.get_pixel(0, 0), "nor does one from a planar surface");

	target.draw(source, {2, 2}, {0, 0, 2, 2});
	assert_equal(0xff00ff00u, target.get_pixel(3, 3), "one inside both draws");
}

// A video's decode thread prepares a picture of the same size for every frame. Allocated again at the size it
// has, a surface keeps its block, where a fresh block of a frame's size is fresh pages to fault in and clear.
static void should_keep_a_surface_block_allocated_again_at_its_size()
{
	core::surface surface;
	auto* const first = surface.alloc(64, 48, core::pixel_format::nv12, core::orientation::top_left, 1.0);
	assert_equal(true, first != nullptr, "the surface is allocated");

	assert_equal(true, surface.alloc(64, 48, core::pixel_format::nv12, core::orientation::right_top, 2.0) == first,
	             "allocated again at its size, it keeps its block");
	assert_equal(2.0, surface.time(), "and takes the new picture's time");
	assert_equal(true, surface.orientation() == core::orientation::right_top, "and its orientation");

	assert_equal(true, surface.alloc(32, 16, core::pixel_format::bgrx8) != nullptr, "another size is allocated");
	assert_equal(true, surface.dimensions() == core::sizei{32, 16} && surface.size() == surface.stride() * 16,
	             "at the size it was asked for");
}

// A surface's view is its memory as a codec or a detector reads it: a planar picture's chroma after its luma rows,
// at their stride, and its range from its colour space; a packed picture has neither.
static void should_view_packed_and_planar_surfaces()
{
	core::surface packed;
	assert_equal(true, packed.alloc(7, 5, core::pixel_format::bgra8, core::orientation::right_top) != nullptr,
	             "a packed surface is allocated");
	const auto p = packed.view();
	assert_equal(true, p.pixels == packed.pixels() && p.stride == static_cast<std::ptrdiff_t>(packed.stride()),
	             "it views the surface's rows");
	assert_equal(true, p.width == 7 && p.height == 5 && p.format == core::pixel_format::bgra8,
	             "at the surface's size and format");
	assert_equal(true, p.orientation == core::orientation::right_top, "turned as the surface is");
	assert_equal(true, p.chroma == nullptr && p.chroma_stride == 0 && !p.limited_range, "with no chroma and no range");

	core::surface planar;
	assert_equal(true, planar.alloc(8, 6, core::pixel_format::nv12) != nullptr, "an NV12 surface is allocated");
	planar.color_space(core::color_space::rec709_limited);
	const auto v = planar.view();
	assert_equal(true, v.chroma == planar.pixels() + planar.stride() * 6 && v.chroma_stride == v.stride,
	             "its chroma follows its luma rows at their stride");
	assert_equal(true, v.limited_range, "at the range its colour space codes");
	planar.color_space(core::color_space::rec2020_full);
	assert_equal(false, planar.view().limited_range, "full range where it says so");

	core::surface none;
	assert_equal(true, none.view().pixels == nullptr && none.view().chroma == nullptr,
	             "an empty surface views nothing");
}

namespace
{
	// The shapes libfiles' and libmug's views have, which core does not include: their formats numbered alike, one
	// orientation a number as EXIF stores it and the other an enum.
	enum class other_format : uint8_t
	{
		bgrx8 = 0,
		nv12 = 1,
		bgra8 = 2,
		rgbx16 = 3,
		rgba16 = 4,
		gray8 = 5,
	};

	enum class other_orientation : uint8_t
	{
		top_left = 1,
		right_top = 6,
	};

	struct files_view
	{
		const uint8_t* pixels = nullptr;
		std::ptrdiff_t stride = 0;
		int width = 0;
		int height = 0;
		other_format format = other_format::bgrx8;
		bool limited_range = false;
		uint16_t orientation = 1;
		const uint8_t* chroma = nullptr;
		std::ptrdiff_t chroma_stride = 0;
	};

	struct mug_view
	{
		const uint8_t* pixels = nullptr;
		std::ptrdiff_t stride = 0;
		int width = 0;
		int height = 0;
		other_format format = other_format::bgrx8;
		bool limited_range = false;
		other_orientation orientation = other_orientation::top_left;
		const uint8_t* chroma = nullptr;
		std::ptrdiff_t chroma_stride = 0;
	};
}

// A surface's view crosses to another library's view of the same shape, and back, member by member: the formats and
// orientations, numbered alike, cast; a format the other has not is kept as its number, for it to refuse.
static void should_cross_to_views_of_the_same_shape()
{
	core::surface planar;
	assert_equal(true, planar.alloc(8, 6, core::pixel_format::nv12, core::orientation::right_top) != nullptr,
	             "an NV12 surface is allocated");
	planar.color_space(core::color_space::rec601_limited);

	const auto files = core::view_as<files_view>(planar.view());
	assert_equal(true, files.pixels == planar.pixels() && files.width == 8 && files.height == 6,
	             "another library's view names the same pixels at the same size");
	assert_equal(true, files.format == other_format::nv12 && files.limited_range, "in the same format and range");
	assert_equal(6, static_cast<int>(files.orientation), "turned as EXIF numbers it");
	assert_equal(true, files.chroma == planar.view().chroma && files.chroma_stride == planar.view().chroma_stride,
	             "with the same chroma plane");

	const auto mug = core::view_as<mug_view>(planar.view());
	assert_equal(true, mug.orientation == other_orientation::right_top, "an orientation that is an enum is cast too");

	const auto back = core::view_of(files);
	assert_equal(true,
	             back.pixels == planar.pixels() && back.format == core::pixel_format::nv12 &&
	                 back.orientation == core::orientation::right_top && back.limited_range,
	             "and a view of that shape comes back the same");

	files_view gray;
	gray.format = other_format::gray8;
	assert_equal(5, static_cast<int>(core::view_of(gray).format), "a format no surface holds keeps its number");
}

// A surface copies a picture another holds - packed rows apart at their own stride, or NV12 with its chroma wherever it
// lies - and refuses what it cannot hold.
static void should_assign_a_picture_another_holds()
{
	const std::vector<uint32_t> frame{0x00102030, 0x00405060, 0x00708090, 0x00A0B0C0, 0x00D0E0F0, 0x00010203};
	core::surface copy;
	assert_equal(true, copy.assign(core::packed_view(frame.data(), 3, 2)), "packed pixels are copied");
	assert_equal(true, copy.dimensions() == core::sizei{3, 2} && copy.format() == core::pixel_format::bgrx8,
	             "at their size and format");
	assert_equal(true, std::memcmp(copy.pixels_line(1), frame.data() + 3, 12) == 0, "row by row");

	// Rows a pixel wider than the picture, as a decoder's padding leaves them.
	const std::vector<uint32_t> padded{1, 2, 99, 3, 4, 99};
	assert_equal(true, copy.assign(core::packed_view(padded.data(), 2, 2, core::pixel_format::bgra8, 12)),
	             "rows apart at their own stride");
	assert_equal(true, std::memcmp(copy.pixels_line(1), padded.data() + 3, 8) == 0, "skip what pads them");
	assert_equal(true, copy.format() == core::pixel_format::bgra8, "and keep the format given");

	std::vector<uint8_t> luma(4 * 2, 0x80);
	const std::vector<uint8_t> chroma{1, 2, 3, 4};
	core::surface_view nv12;
	nv12.pixels = luma.data();
	nv12.stride = 4;
	nv12.width = 4;
	nv12.height = 2;
	nv12.format = core::pixel_format::nv12;
	nv12.limited_range = true;
	nv12.chroma = chroma.data();
	nv12.chroma_stride = 4;
	assert_equal(true, copy.assign(nv12), "NV12 with its chroma elsewhere is copied");
	const auto* const copied_chroma = copy.view().chroma;
	assert_equal(true, copied_chroma != nullptr && std::memcmp(copied_chroma, chroma.data(), 4) == 0,
	             "its chroma after its luma");
	assert_equal(true, copy.color_space() == core::color_space::rec601_limited, "in the range the view says");

	copy.color_space(core::color_space::rec2020_full);
	copy.chroma_siting(core::chroma_siting::left);
	core::surface clone;
	assert_equal(true, clone.assign(copy.view()), "a surface provides a view that can be copied");
	assert_equal(true,
	             clone.color_space() == core::color_space::rec2020_full &&
	                 clone.chroma_siting() == core::chroma_siting::left,
	             "the copy keeps the matrix, range and siting");

	const auto before = copy.pixels();
	core::surface_view none = nv12;
	none.format = core::pixel_format::none;
	assert_equal(false, copy.assign(none), "a view of no format is refused");
	auto odd = nv12;
	odd.width = 3;
	assert_equal(false, copy.assign(odd), "as is a planar picture of an odd size");
	auto short_rows = core::packed_view(frame.data(), 3, 2, core::pixel_format::bgrx8, 8);
	assert_equal(false, copy.assign(short_rows), "and rows shorter than the picture");
	assert_equal(false, copy.assign(copy.view()), "and the surface's own pixels");
	assert_equal(true, copy.pixels() == before && copy.format() == core::pixel_format::nv12,
	             "each leaving the surface as it was");
}

// Each displayed pixel against the stored one it comes from, for every transform an orientation names.
// The mirrored four answered nothing, so a caller turning a photo upright left it mirrored or sideways.
static void check_transforms_for_every_orientation(const core::pixel_format format)
{
	core::surface stored;
	assert_equal(true, stored.alloc(3, 2, format) != nullptr, "stored fixture allocated");
	const auto at = [](const int x, const int y)
	{
		return 0xff000000u | static_cast<uint32_t>(y * 16 + x);
	};
	for (auto y = 0; y < 2; ++y)
		for (auto x = 0; x < 3; ++x) stored.set_pixel(x, y, at(x, y));

	struct expectation
	{
		core::simple_transform transform;
		core::sizei extent;
		// The stored pixel shown at the displayed top-left, top-right and bottom-left corners.
		core::pointi top_left, top_right, bottom_left;
	};

	const expectation expected[] = {
		{core::simple_transform::flip_h, {3, 2}, {2, 0}, {0, 0}, {2, 1}},
		{core::simple_transform::rot_180, {3, 2}, {2, 1}, {0, 1}, {2, 0}},
		{core::simple_transform::flip_v, {3, 2}, {0, 1}, {2, 1}, {0, 0}},
		{core::simple_transform::transpose, {2, 3}, {0, 0}, {0, 1}, {2, 0}},
		{core::simple_transform::rot_270, {2, 3}, {0, 1}, {0, 0}, {2, 1}},
		{core::simple_transform::transverse, {2, 3}, {2, 1}, {2, 0}, {0, 1}},
		{core::simple_transform::rot_90, {2, 3}, {2, 0}, {2, 1}, {0, 0}},
	};

	for (const auto& e : expected)
	{
		const auto name = std::format("{} transform {}", core::to_string(format), static_cast<int>(e.transform));
		const auto turned = stored.transform(e.transform);
		assert_equal(true, turned != nullptr, name + " gives a surface");
		if (!turned) continue;

		assert_equal(true, turned->format() == format, name + " keeps the format");
		assert_equal(e.extent.cx, turned->dimensions().cx, name + " width");
		assert_equal(e.extent.cy, turned->dimensions().cy, name + " height");
		const auto right = e.extent.cx - 1;
		const auto bottom = e.extent.cy - 1;
		assert_equal(at(e.top_left.x, e.top_left.y), turned->get_pixel(0, 0), name + " top-left");
		assert_equal(at(e.top_right.x, e.top_right.y), turned->get_pixel(right, 0), name + " top-right");
		assert_equal(at(e.bottom_left.x, e.bottom_left.y), turned->get_pixel(0, bottom), name + " bottom-left");
	}

	assert_equal(true, stored.transform(core::simple_transform::none) == nullptr, "none asks for no copy");
}

// A wide surface moves eight bytes a pixel, which a turn that assumed four would tear.
static void should_transform_surfaces_for_every_orientation()
{
	check_transforms_for_every_orientation(core::pixel_format::bgrx8);
	check_transforms_for_every_orientation(core::pixel_format::rgbx16);
}

// An enlargement is what area_downscale refuses, and it is the case the software backend hits every
// frame when the window is larger than the video. swscale answers it with an RGB->YUV->RGB round
// trip through its scalar full-chroma converter, so this path exists to keep it out of that.
static void should_bilinear_resize_packed_surfaces()
{
	const auto make_source = [](const int cx, const int cy)
	{
		auto s = std::make_shared<core::surface>();
		s->alloc(cx, cy, core::pixel_format::bgra8, core::orientation::left_bottom);
		s->color_space(core::color_space::rec709_limited);
		return s;
	};

	// Two samples widened to four. Sampling at centres and clamping the outer half sample is what
	// keeps the ends exact; extrapolating instead is what puts a dark fringe round an enlargement.
	{
		const auto src = make_source(2, 1);
		auto* const row = src->pixels_line(0);
		row[0] = row[1] = row[2] = row[3] = 0;
		row[4] = row[5] = row[6] = row[7] = 200;

		core::surface_ptr dst;
		assert_equal(true, core::bilinear_resize(src, dst, {4, 1}), "widen a two sample ramp");
		assert_equal(true, dst->dimensions() == core::sizei{4, 1}, "enlarged dimensions");
		assert_equal(true, dst->format() == core::pixel_format::bgra8, "enlarged format");
		assert_equal(true, dst->orientation() == core::orientation::left_bottom, "enlarged orientation");
		assert_equal(true, dst->color_space() == core::color_space::rec709_limited, "enlarged colour space");

		const auto* const out = dst->pixels_line(0);
		assert_equal(0, static_cast<int>(out[0]), "first sample keeps the source end");
		assert_equal(50, static_cast<int>(out[4]), "quarter weight");
		assert_equal(150, static_cast<int>(out[8]), "three quarter weight");
		assert_equal(200, static_cast<int>(out[12]), "last sample keeps the source end");
	}

	// A flat surface must survive any enlargement untouched, which a pair of weights not summing to
	// 256 would shift.
	{
		const auto src = make_source(7, 5);

		for (auto y = 0; y < 5; ++y)
		{
			auto* const row = src->pixels_line(y);

			for (auto x = 0; x < 7; ++x)
			{
				row[x * 4 + 0] = 19;
				row[x * 4 + 1] = 140;
				row[x * 4 + 2] = 233;
				row[x * 4 + 3] = 77;
			}
		}

		core::surface_ptr dst;
		assert_equal(true, core::bilinear_resize(src, dst, {31, 22}), "enlarge a flat surface");

		auto flat = true;

		for (auto y = 0; y < 22; ++y)
		{
			const auto* const row = dst->pixels_line(y);

			for (auto x = 0; x < 31; ++x)
			{
				flat = flat && row[x * 4 + 0] == 19 && row[x * 4 + 1] == 140 && row[x * 4 + 2] == 233 &&
				       row[x * 4 + 3] == 77;
			}
		}

		assert_equal(true, flat, "an enlarged flat surface is unchanged");
	}

	// One axis growing while the other shrinks is neither a reduction nor an enlargement, so
	// area_downscale refuses it and this is what answers it.
	{
		const auto src = make_source(16, 16);
		core::surface_ptr dst;
		assert_equal(false, core::area_downscale(src, dst, {32, 8}), "the area filter refuses a mixed resize");
		assert_equal(true, core::bilinear_resize(src, dst, {32, 8}), "bilinear takes a mixed resize");
		assert_equal(true, dst->dimensions() == core::sizei{32, 8}, "mixed resize dimensions");
	}

	// Planar surfaces are four bytes a pixel to this walk; they belong to swscale.
	{
		core::surface nv12;
		nv12.alloc(8, 8, core::pixel_format::nv12);
		const auto nv12_view = core::const_surface_ptr(&nv12, [](const core::surface*) {});

		core::surface_ptr dst;
		assert_equal(false, core::bilinear_resize(nv12_view, dst, {16, 16}), "refuse a planar format");
	}
}

static void should_area_downscale_packed_and_planar_surfaces()
{
	const auto make_source = [](const int cx, const int cy, const core::pixel_format format)
	{
		auto s = std::make_shared<core::surface>();
		s->alloc(cx, cy, format, core::orientation::left_bottom);
		s->color_space(core::color_space::rec709_limited);
		return s;
	};

	// A flat source must survive a reduction untouched. Any weight run that does not sum to exactly
	// 256 shifts the level here, which is the failure this whole scheme has to rule out.
	{
		const auto src = make_source(97, 61, core::pixel_format::bgra8);

		for (auto y = 0; y < 61; ++y)
		{
			auto* const row = src->pixels_line(y);
			for (auto x = 0; x < 97; ++x)
			{
				row[x * 4 + 0] = 17;
				row[x * 4 + 1] = 134;
				row[x * 4 + 2] = 251;
				row[x * 4 + 3] = 200;
			}
		}

		core::surface_ptr dst;
		assert_equal(true, core::area_downscale(src, dst, {13, 9}), "reduce a flat surface");
		assert_equal(true, dst->dimensions() == core::sizei{13, 9}, "reduced dimensions");
		assert_equal(true, dst->format() == core::pixel_format::bgra8, "reduced format");
		assert_equal(true, dst->orientation() == core::orientation::left_bottom, "reduced orientation");
		assert_equal(true, dst->color_space() == core::color_space::rec709_limited, "reduced colour space");

		for (auto y = 0; y < 9; ++y)
		{
			const auto* const row = dst->pixels_line(y);

			for (auto x = 0; x < 13; ++x)
			{
				assert_equal(17, static_cast<int>(row[x * 4 + 0]), "flat blue");
				assert_equal(134, static_cast<int>(row[x * 4 + 1]), "flat green");
				assert_equal(251, static_cast<int>(row[x * 4 + 2]), "flat red");
				assert_equal(200, static_cast<int>(row[x * 4 + 3]), "flat alpha");
			}
		}
	}

	// An exact 2:1 reduction must be the mean of each 2x2 block, so a checkerboard of 0 and 200
	// answers 100 everywhere. Nearest neighbour or a dropped contribution cannot produce that.
	{
		const auto src = make_source(64, 64, core::pixel_format::bgrx8);

		for (auto y = 0; y < 64; ++y)
		{
			auto* const row = src->pixels_line(y);
			for (auto x = 0; x < 64; ++x)
			{
				const auto v = static_cast<uint8_t>(((x + y) & 1) ? 200 : 0);
				row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = row[x * 4 + 3] = v;
			}
		}

		core::surface_ptr dst;
		assert_equal(true, core::area_downscale(src, dst, {32, 32}), "reduce a checkerboard");

		for (auto y = 0; y < 32; ++y)
		{
			const auto* const row = dst->pixels_line(y);
			for (auto x = 0; x < 32; ++x)
			{
				assert_equal(100, static_cast<int>(row[x * 4 + 1]), "checkerboard mean");
			}
		}
	}

	// A horizontal ramp reduced 4:1 must stay monotonic and keep its ends, which a wrong first index
	// or a truncated run would break.
	{
		const auto src = make_source(256, 8, core::pixel_format::bgrx8);

		for (auto y = 0; y < 8; ++y)
		{
			auto* const row = src->pixels_line(y);
			for (auto x = 0; x < 256; ++x)
			{
				row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = static_cast<uint8_t>(x);
				row[x * 4 + 3] = 255;
			}
		}

		core::surface_ptr dst;
		assert_equal(true, core::area_downscale(src, dst, {64, 2}), "reduce a ramp");

		const auto* const row = dst->pixels_line(0);
		assert_equal(2, static_cast<int>(row[0]), "ramp first sample");
		assert_equal(254, static_cast<int>(row[63 * 4]), "ramp last sample");

		auto monotonic = true;
		for (auto x = 1; x < 64; ++x) monotonic = monotonic && row[x * 4] > row[(x - 1) * 4];
		assert_equal(true, monotonic, "ramp stays monotonic");
	}

	// Refusals hand the work back to swscale rather than producing a wrong picture.
	{
		const auto rgb = make_source(8, 8, core::pixel_format::bgrx8);
		core::surface_ptr dst;
		assert_equal(false, core::area_downscale(rgb, dst, {16, 4}), "refuse an enlargement");
		assert_equal(false, core::area_downscale(rgb, dst, {0, 4}), "refuse an empty extent");

		// P010 samples are 16 bit, which the Q8 accumulators cannot hold.
		core::surface p010;
		p010.alloc(8, 8, core::pixel_format::p010);
		const auto p010_view = core::const_surface_ptr(&p010, [](const core::surface*) {});
		assert_equal(false, core::area_downscale(p010_view, dst, {4, 4}), "refuse a 16 bit planar format");

		// NV12 chroma is one pair per 2x2 luma block, so an odd extent has no whole answer.
		core::surface nv12;
		nv12.alloc(8, 8, core::pixel_format::nv12);
		const auto nv12_view = core::const_surface_ptr(&nv12, [](const core::surface*) {});
		assert_equal(false, core::area_downscale(nv12_view, dst, {5, 4}), "refuse an odd nv12 extent");
	}

	// NV12 reduces as two planes: the luma on its own, and the interleaved chroma pair at half the
	// extent. A flat picture must survive both, and U must not bleed into V.
	{
		core::surface nv12;
		nv12.alloc(64, 32, core::pixel_format::nv12);
		nv12.color_space(core::color_space::rec601_full);

		const auto stride = nv12.stride();
		auto* const luma = nv12.pixels();
		auto* const chroma = luma + stride * 32;

		for (auto y = 0; y < 32; ++y)
		{
			auto* const row = luma + stride * y;
			for (auto x = 0; x < 64; ++x) row[x] = static_cast<uint8_t>(((x + y) & 1) ? 200 : 0);
		}

		for (auto y = 0; y < 16; ++y)
		{
			auto* const row = chroma + stride * y;
			for (auto x = 0; x < 32; ++x)
			{
				row[x * 2] = 90;
				row[x * 2 + 1] = 210;
			}
		}

		const auto nv12_view = core::const_surface_ptr(&nv12, [](const core::surface*) {});

		core::surface_ptr dst;
		assert_equal(true, core::area_downscale(nv12_view, dst, {32, 16}), "reduce an nv12 surface");
		assert_equal(true, dst->format() == core::pixel_format::nv12, "reduced nv12 format");
		assert_equal(true, dst->color_space() == core::color_space::rec601_full, "reduced nv12 colour space");

		const auto dst_stride = dst->stride();
		auto luma_correct = true;

		for (auto y = 0; y < 16; ++y)
		{
			const auto* const row = dst->pixels() + dst_stride * y;
			for (auto x = 0; x < 32; ++x) luma_correct = luma_correct && row[x] == 100;
		}

		assert_equal(true, luma_correct, "nv12 luma is the 2x2 mean");

		auto chroma_correct = true;

		for (auto y = 0; y < 8; ++y)
		{
			const auto* const row = dst->pixels() + dst_stride * 16 + dst_stride * y;
			for (auto x = 0; x < 16; ++x)
			{
				chroma_correct = chroma_correct && row[x * 2] == 90 && row[x * 2 + 1] == 210;
			}
		}

		assert_equal(true, chroma_correct, "nv12 chroma keeps u and v apart");
	}

	// Same size on one axis is still a reduction; the identity run must not be rejected or shifted.
	{
		const auto src = make_source(40, 10, core::pixel_format::bgrx8);

		for (auto y = 0; y < 10; ++y)
		{
			auto* const row = src->pixels_line(y);
			for (auto x = 0; x < 40; ++x)
			{
				row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = row[x * 4 + 3] = static_cast<uint8_t>(
					(x == 20) ? 240 : 10);
			}
		}

		core::surface_ptr dst;
		assert_equal(true, core::area_downscale(src, dst, {40, 5}), "reduce one axis only");
		assert_equal(240, static_cast<int>(dst->pixels_line(0)[20 * 4]), "identity axis keeps the column");
		assert_equal(10, static_cast<int>(dst->pixels_line(0)[19 * 4]), "identity axis keeps its neighbour");
	}

	// The AVX2 and SSE2 accumulators must agree byte for byte, or a picture would depend on the CPU
	// it was reduced on. Sizes are deliberately not multiples of the vector widths so both the wide
	// loops and their scalar tails are covered.
	{
		const auto src = make_source(211, 97, core::pixel_format::bgra8);
		auto seed = 0x9e3779b9u;

		for (auto y = 0; y < 97; ++y)
		{
			auto* const row = src->pixels_line(y);

			for (auto x = 0; x < 211 * 4; ++x)
			{
				seed = seed * 1664525u + 1013904223u;
				row[x] = static_cast<uint8_t>(seed >> 24);
			}
		}

		for (const auto extent : {core::sizei{53, 29}, core::sizei{211, 12}, core::sizei{7, 97}, core::sizei{210, 96}})
		{
			core::surface_ptr wide;
			core::surface_ptr baseline;
			assert_equal(true, core::area_downscale(src, wide, extent), "reduce with the selected width");
			assert_equal(true, core::area_downscale_baseline(src, baseline, extent), "reduce with the SSE2 baseline");

			auto identical = true;

			for (auto y = 0; y < extent.cy; ++y)
			{
				identical = identical && memcmp(wide->pixels_line(y), baseline->pixels_line(y),
				                                static_cast<size_t>(extent.cx) * 4u) == 0;
			}

			assert_equal(true, identical, std::format("SIMD widths agree at {}x{}", extent.cx, extent.cy));
		}
	}
}

// Sixteen bits a channel hold every byte exactly, so a picture widened and narrowed again comes back as it
// was; narrowing rounds to the nearest level rather than truncating, which would darken by half a level.
static void should_convert_surfaces_between_eight_and_sixteen_bits()
{
	const auto bytes = std::make_shared<core::surface>();
	assert_equal(true, bytes->alloc(256, 1, core::pixel_format::bgra8) != nullptr, "byte ramp allocated");

	for (auto x = 0; x < 256; ++x)
	{
		auto* const p = bytes->pixels_line(0) + x * 4;
		p[0] = static_cast<uint8_t>(x);
		p[1] = static_cast<uint8_t>(255 - x);
		p[2] = static_cast<uint8_t>(x * 7);
		p[3] = static_cast<uint8_t>(x * 3);
	}

	const auto wide = core::to_16_bit(bytes);
	assert_equal(true, wide != nullptr && wide->format() == core::pixel_format::rgba16, "widened with its alpha");
	if (!wide) return;

	const auto* const first = std::bit_cast<const uint16_t*>(wide->pixels_line(0)) + 2 * 4;
	assert_equal(14u * 257u, static_cast<uint32_t>(first[0]), "red first, each byte times 257");
	assert_equal(2u * 257u, static_cast<uint32_t>(first[2]), "blue third");

	const auto back = core::to_8_bit(wide);
	assert_equal(true, back != nullptr && back->format() == core::pixel_format::bgra8, "narrowed with its alpha");
	if (!back) return;
	assert_equal(0, std::memcmp(bytes->pixels_line(0), back->pixels_line(0), 256 * 4), "the round trip is exact");

	const auto opaque = std::make_shared<core::surface>();
	assert_equal(true, opaque->alloc(4, 1, core::pixel_format::rgbx16) != nullptr, "wide fixture allocated");
	auto* const channels = std::bit_cast<uint16_t*>(opaque->pixels_line(0));
	const uint16_t reds[] = {0, 128, 129, 65535};

	for (auto x = 0; x < 4; ++x)
	{
		channels[x * 4 + 0] = reds[x];
		channels[x * 4 + 1] = 0;
		channels[x * 4 + 2] = 0;
		channels[x * 4 + 3] = 0xffff;
	}

	const auto narrow = core::to_8_bit(opaque);
	assert_equal(true, narrow != nullptr && narrow->format() == core::pixel_format::bgrx8,
	             "an opaque one stays opaque");
	if (!narrow) return;

	const auto* const out = narrow->pixels_line(0);
	const uint8_t expected[] = {0, 0, 1, 255};
	for (auto x = 0; x < 4; ++x)
	{
		assert_equal(static_cast<uint32_t>(expected[x]), static_cast<uint32_t>(out[x * 4 + 2]),
		             "red rounds to the nearest level");
	}

	assert_equal(true, core::to_8_bit(narrow) == narrow, "a packed surface is already eight bits");
	assert_equal(true, core::to_16_bit(wide) == wide, "and a wide one sixteen");
}

// A wide picture reduces and enlarges as a packed one does, at its own precision.
static void should_resize_wide_surfaces()
{
	const auto source = std::make_shared<core::surface>();
	assert_equal(true, source->alloc(4, 2, core::pixel_format::rgbx16) != nullptr, "wide source allocated");

	for (auto y = 0; y < 2; ++y)
	{
		auto* const row = std::bit_cast<uint16_t*>(source->pixels_line(y));
		for (auto x = 0; x < 4; ++x)
		{
			row[x * 4 + 0] = static_cast<uint16_t>(1000 * (x + 1) + 3 * y);
			row[x * 4 + 1] = static_cast<uint16_t>(60000 - 1000 * x);
			row[x * 4 + 2] = 1;
			row[x * 4 + 3] = 0xffff;
		}
	}

	core::surface_ptr reduced;
	assert_equal(true, core::area_downscale(source, reduced, {2, 1}), "a wide surface reduces");
	if (!reduced) return;

	assert_equal(true, reduced->format() == core::pixel_format::rgbx16, "keeping its format");
	const auto* const r = std::bit_cast<const uint16_t*>(reduced->pixels_line(0));
	// The left pair averages 1000, 2000, 1003 and 2003; a byte-precision path could not answer 1502.
	assert_equal(1502u, static_cast<uint32_t>(r[0]), "averaged at sixteen bits");
	assert_equal(59500u, static_cast<uint32_t>(r[1]), "every channel");
	assert_equal(0xffffu, static_cast<uint32_t>(r[3]), "and still opaque");

	core::surface_ptr enlarged;
	assert_equal(true, core::bilinear_resize(source, enlarged, {8, 2}), "a wide surface enlarges");
	if (!enlarged) return;

	assert_equal(true, enlarged->format() == core::pixel_format::rgbx16, "keeping its format");
	const auto* const e = std::bit_cast<const uint16_t*>(enlarged->pixels_line(0));
	auto rising = true;
	for (auto x = 1; x < 8; ++x) rising = rising && e[x * 4] >= e[(x - 1) * 4];
	assert_equal(true, rising, "the ramp stays a ramp");
	assert_equal(true, e[4] > 1000 && e[4] < 2000, "with values between its samples");
}

static void should_reject_overflowing_stride_and_draw_bounds()
{
	assert_equal(0, core::calc_stride(0, 4), "zero width produces zero stride");
	assert_equal(0, core::calc_stride(-4, 4), "negative width produces zero stride");
	assert_equal(0, core::calc_stride(4, 0), "zero bpp produces zero stride");
	assert_equal(0, core::calc_stride(INT_MAX, 4), "overflowing width produces zero stride");
	assert_equal(0, core::calc_stride(INT_MAX / 4 + 1, 4), "near-overflowing width produces zero stride");

	bool threw = false;
	try
	{
		core::surface huge;
		(void)huge.alloc(INT_MAX, 1, core::pixel_format::bgra8);
	}
	catch (const core::app_exception&)
	{
		threw = true;
	}
	assert_equal(true, threw, "alloc throws on overflowing stride");

	core::surface dst;
	core::surface src;
	assert_equal(true, dst.alloc(4, 4, core::pixel_format::bgra8) != nullptr, "dst allocated");
	assert_equal(true, src.alloc(2, 2, core::pixel_format::bgra8) != nullptr, "src allocated");
	for (int y = 0; y < 4; ++y)
		for (int x = 0; x < 4; ++x) dst.set_pixel(x, y, 0xff112233u);
	for (int y = 0; y < 2; ++y)
		for (int x = 0; x < 2; ++x) src.set_pixel(x, y, 0xffddeeffu);

	// Signed int addition INT_MAX + 2 wraps negative; draw must still reject it.
	dst.draw(src, {INT_MAX, 0}, {0, 0, 2, 2});
	dst.draw(src, {0, INT_MAX}, {0, 0, 2, 2});
	assert_equal(0xff112233u, dst.get_pixel(0, 0), "overflowing draw location leaves dst intact");

	// Valid in-bounds draw still works cleanly.
	dst.draw(src, {2, 2}, {0, 0, 2, 2});
	assert_equal(0xffddeeffu, dst.get_pixel(2, 2), "valid draw copies pixels");
	assert_equal(0xff112233u, dst.get_pixel(1, 2), "and leaves neighbours intact");
}

void register_render_surface_tests(test_registry& tests)
{
	tests.add("Should unpremultiply surface alpha"s, should_unpremultiply_surface_alpha);
	tests.add("Should leave planar surfaces to planar readers"s, should_leave_planar_surfaces_to_planar_readers);
	tests.add("Should draw only inside both surfaces"s, should_draw_only_inside_both_surfaces);
	tests.add("Should reject overflowing stride and draw bounds"s, should_reject_overflowing_stride_and_draw_bounds);
	tests.add("Should view packed and planar surfaces"s, should_view_packed_and_planar_surfaces);
	tests.add("Should cross to views of the same shape"s, should_cross_to_views_of_the_same_shape);
	tests.add("Should assign a picture another holds"s, should_assign_a_picture_another_holds);
	tests.add("Should keep a surface block allocated again at its size"s,
	          should_keep_a_surface_block_allocated_again_at_its_size);
	tests.add("Should transform surfaces for every orientation"s, should_transform_surfaces_for_every_orientation);
	tests.add("Should convert surfaces between eight and sixteen bits"s,
	          should_convert_surfaces_between_eight_and_sixteen_bits);
	tests.add("Should resize wide surfaces"s, should_resize_wide_surfaces);
	tests.add("Should area downscale packed and planar surfaces"s, should_area_downscale_packed_and_planar_surfaces);
	tests.add("Should bilinear resize packed surfaces"s, should_bilinear_resize_packed_surfaces);
}
