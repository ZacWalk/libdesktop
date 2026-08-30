// libdesktop-render's pixel kernel tests: every implementation the processor runs - SSE2, AVX2, NEON - against the
// plain one on random rows, each one's pixels the same however a row is cut, and the blends within a level of
// blend_over.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"
#include "raster.h"
#include "test.h"

#include <random>

using namespace std::literals;

namespace
{
	using render::raster::alpha_one;
	using render::raster::kernels;

	constexpr int row_length = 67;

	struct random_rows
	{
		std::mt19937 engine{20261128u};

		uint32_t pixel() { return static_cast<uint32_t>(engine()); }

		uint8_t byte() { return static_cast<uint8_t>(engine() & 0xff); }

		float unit() { return static_cast<float>(engine() & 0xffffff) / static_cast<float>(0xffffff); }

		std::vector<uint32_t> pixels(const int n)
		{
			std::vector<uint32_t> result(static_cast<size_t>(n));
			for (auto& p : result) p = pixel();
			return result;
		}

		// Coverage with the values a mask has most: none, whole, and the edges between.
		std::vector<uint8_t> mask(const int n)
		{
			std::vector<uint8_t> result(static_cast<size_t>(n));
			for (auto& m : result)
			{
				const auto pick = engine() % 4;
				m = pick == 0 ? 0 : (pick == 1 ? 255 : byte());
			}
			return result;
		}

		std::vector<uint16_t> alphas(const int n)
		{
			std::vector<uint16_t> result(static_cast<size_t>(n));
			for (auto& a : result)
			{
				const auto pick = engine() % 4;
				a = static_cast<uint16_t>(pick == 0 ? 0 : (pick == 1 ? alpha_one : engine() % alpha_one));
			}
			return result;
		}
	};

	int worst_channel(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
	{
		auto worst = 0;
		for (size_t i = 0; i < a.size(); ++i)
		{
			for (auto shift = 0; shift < 32; shift += 8)
			{
				const auto d = std::abs(static_cast<int>(a[i] >> shift & 0xff) -
				                        static_cast<int>(b[i] >> shift & 0xff));
				worst = std::max(worst, d);
			}
		}
		return worst;
	}

	// A kernel's row run whole, and again in two pieces split at every point, against the plain kernel's.
	template <typename Run>
	void check_rows(const kernels& k, const std::string_view what, const std::vector<uint32_t>& start, Run&& run)
	{
		auto expected = start;
		run(render::raster::plain(), expected.data(), 0, row_length);

		auto whole = start;
		run(k, whole.data(), 0, row_length);
		assert_equal(true, whole == expected, std::string(what), std::format("{} draws what plain C++ draws", k.name));

		auto split_differs = 0;
		for (auto cut = 1; cut < row_length; cut += 3)
		{
			auto pieces = start;
			run(k, pieces.data(), 0, cut);
			run(k, pieces.data() + cut, cut, row_length - cut);
			if (pieces != whole) ++split_differs;
		}

		assert_equal(0, split_differs, std::string(what), std::format("{} draws a row cut in two as one", k.name));
	}

	void should_blend_rows_as_plain_kernels_do()
	{
		random_rows random;

		for (auto round = 0; round < 40; ++round)
		{
			const auto start = random.pixels(row_length);
			const auto source = random.pixels(row_length);
			const auto mask = random.mask(row_length);
			const auto alphas = random.alphas(row_length);
			const auto colour_alpha = round % 3 == 0 ? 1.0f : random.unit();
			const auto solid = render::raster::make_solid(random.unit(), random.unit(), random.unit(), colour_alpha);
			const auto constant = 1 + random.engine() % (alpha_one - 1);
			const auto image_alpha = round % 4 == 0 ? alpha_one : 1 + random.engine() % alpha_one;

			for (const auto* const k : render::raster::available())
			{
				check_rows(*k, "blend_solid", start, [&](const kernels& with, uint32_t* dst, int, const int n)
				{ with.blend_solid(dst, n, solid, constant); });
				check_rows(*k, "blend_mask", start, [&](const kernels& with, uint32_t* dst, const int at, const int n)
				{ with.blend_mask(dst, mask.data() + at, n, solid); });
				check_rows(*k, "blend_alpha", start, [&](const kernels& with, uint32_t* dst, const int at, const int n)
				{ with.blend_alpha(dst, alphas.data() + at, n, solid); });
				check_rows(*k, "blend_pixels", start, [&](const kernels& with, uint32_t* dst, const int at, const int n)
				{ with.blend_pixels(dst, source.data() + at, alphas.data() + at, n); });

				for (const auto has_alpha : {false, true})
				{
					check_rows(*k, has_alpha ? "blend_image with alpha" : "blend_image", start,
					           [&](const kernels& with, uint32_t* dst, const int at, const int n)
					{ with.blend_image(dst, source.data() + at, n, image_alpha, has_alpha); });
				}
			}
		}
	}

	// A glyph's rows at once, at every width up to twenty so that every tail is taken, as the plain kernel blends them a
	// row at a time - and nothing beside the rectangle touched.
	void should_blend_a_glyph_as_its_rows()
	{
		random_rows random;
		constexpr int rows = 5;
		constexpr int pitch = 24;
		constexpr int mask_pitch = 29;

		for (auto width = 1; width <= 20; ++width)
		{
			const auto start = random.pixels(pitch * rows);
			const auto mask = random.mask(mask_pitch * rows);
			const auto solid = render::raster::make_solid(random.unit(), random.unit(), random.unit(),
			                                              width % 3 == 0 ? 1.0f : random.unit());

			auto expected = start;
			for (auto y = 0; y < rows; ++y)
				render::raster::plain().blend_mask(expected.data() + y * pitch + 2, mask.data() + y * mask_pitch + 3,
				                                   width, solid);

			for (const auto* const k : render::raster::available())
			{
				auto drawn = start;
				k->blend_mask_rect(reinterpret_cast<uint8_t*>(drawn.data() + 2), pitch * 4, mask.data() + 3, mask_pitch,
				                   width, rows, solid);
				assert_equal(true, drawn == expected, std::format("{} pixels wide", width),
				             std::format("{} blends a glyph as plain C++ blends its rows", k->name));
			}
		}
	}

	// The integer blends against blend_over, the float arithmetic they stand for: within a level.
	void should_blend_within_a_level_of_blend_over()
	{
		random_rows random;
		auto worst_mask = 0;
		auto worst_solid = 0;
		auto worst_image = 0;

		for (auto round = 0; round < 200; ++round)
		{
			const core::color c(random.unit(), random.unit(), random.unit(), round % 5 == 0 ? 1.0f : random.unit());
			const auto solid = render::raster::make_solid(c.r, c.g, c.b, c.a);
			const auto start = random.pixels(row_length);
			const auto mask = random.mask(row_length);
			const auto& k = render::raster::best();

			auto reference = start;
			for (auto i = 0; i < row_length; ++i)
			{
				if (mask[i]) render::blend_over(reinterpret_cast<uint8_t*>(&reference[i]), c, mask[i] / 255.0f, true);
				reference[i] |= 0xff000000u;
			}

			auto drawn = start;
			k.blend_mask(drawn.data(), mask.data(), row_length, solid);
			for (auto& p : drawn) p |= 0xff000000u;
			worst_mask = std::max(worst_mask, worst_channel(reference, drawn));

			if (solid.alpha > 0 && solid.alpha < alpha_one)
			{
				reference = start;
				for (auto& p : reference) render::blend_over(reinterpret_cast<uint8_t*>(&p), c, 1.0f, true);
				drawn = start;
				k.blend_solid(drawn.data(), row_length, solid, solid.alpha);
				worst_solid = std::max(worst_solid, worst_channel(reference, drawn));
			}

			const auto source = random.pixels(row_length);
			const auto alpha = random.unit();
			reference = start;
			for (auto i = 0; i < row_length; ++i)
			{
				auto* const p = reinterpret_cast<uint8_t*>(&reference[i]);
				const auto* const s = reinterpret_cast<const uint8_t*>(&source[i]);
				render::blend_over_bgra(p, s[0], s[1], s[2], s[3] / 255.0f * alpha, true);
				reference[i] |= 0xff000000u;
			}
			drawn = start;
			k.blend_image(drawn.data(), source.data(), row_length, render::raster::to_alpha(alpha), true);
			for (auto& p : drawn) p |= 0xff000000u;
			worst_image = std::max(worst_image, worst_channel(reference, drawn));
		}

		assert_equal(true, worst_mask <= 1, std::format("a mask blend is within {} levels of blend_over", worst_mask));
		assert_equal(true, worst_solid <= 1, std::format("a solid blend is within {} levels", worst_solid));
		assert_equal(true, worst_image <= 1, std::format("an image blend is within {} levels", worst_image));
	}

	// The separable filter and the YUV rows take every pixel through the same float steps, so each implementation
	// draws what plain C++ does, and a row cut in two draws what it does whole.
	void should_filter_and_convert_as_plain_kernels_do()
	{
		random_rows random;
		constexpr int source_width = 41;
		std::vector<uint8_t> source(static_cast<size_t>(source_width) * 4);
		for (auto& b : source) b = random.byte();

		for (const auto taps : {2, 4})
		{
			std::vector<int> offsets(static_cast<size_t>(row_length) * taps);
			std::vector<float> weights(offsets.size());
			for (auto i = 0; i < row_length; ++i)
			{
				render::build_taps(i * 0.61 - 0.3, source_width, 4, taps,
				                   offsets.data() + static_cast<size_t>(i) * taps,
				                   weights.data() + static_cast<size_t>(i) * taps);
			}

			std::vector<float> rows_plain(static_cast<size_t>(row_length) * 4 * 4);
			for (auto j = 0; j < 4; ++j)
				render::raster::plain().filter_row(rows_plain.data() + static_cast<size_t>(j) * row_length * 4,
				                                   source.data(), offsets.data(), weights.data(), taps, row_length);
			const float* rows[4];
			for (auto j = 0; j < 4; ++j) rows[j] = rows_plain.data() + static_cast<size_t>(j) * row_length * 4;
			const float column_weights[4] = {-0.07f, 0.55f, 0.61f, -0.09f};
			const float pair_weights[2] = {0.3f, 0.7f};
			const auto* const vertical = taps == 2 ? pair_weights : column_weights;

			for (const auto* const k : render::raster::available())
			{
				std::vector<float> across(static_cast<size_t>(row_length) * 4);
				k->filter_row(across.data(), source.data(), offsets.data(), weights.data(), taps, row_length);
				auto filtered_alike = true;
				for (size_t i = 0; i < across.size(); ++i)
					filtered_alike = filtered_alike && std::abs(across[i] - rows_plain[i]) <= 1e-3f;
				assert_equal(true, filtered_alike, k->name, "a row filters across as plain C++ filters it");

				for (const auto has_alpha : {false, true})
				{
					std::vector<uint32_t> expected(static_cast<size_t>(row_length));
					std::vector<uint16_t> expected_alpha(expected.size());
					render::raster::plain().filter_column(expected.data(), expected_alpha.data(), rows, vertical, taps,
					                                      row_length, 90.0f, has_alpha);

					std::vector<uint32_t> whole(expected.size());
					std::vector<uint16_t> whole_alpha(expected.size());
					k->filter_column(whole.data(), whole_alpha.data(), rows, vertical, taps, row_length, 90.0f,
					                 has_alpha);
					assert_equal(true, worst_channel(expected, whole) <= 1, k->name, "rows filter down as plain C++'s");

					std::vector<uint32_t> pieces(expected.size());
					std::vector<uint16_t> pieces_alpha(expected.size());
					const auto cut = 13;
					const float* rest[4];
					for (auto j = 0; j < 4; ++j) rest[j] = rows[j] + static_cast<size_t>(cut) * 4;
					k->filter_column(pieces.data(), pieces_alpha.data(), rows, vertical, taps, cut, 90.0f, has_alpha);
					k->filter_column(pieces.data() + cut, pieces_alpha.data() + cut, rest, vertical, taps,
					                 row_length - cut, 90.0f, has_alpha);
					assert_equal(true, pieces == whole && pieces_alpha == whole_alpha, k->name,
					             "a row cut in two filters as one");
				}
			}
		}

		const auto matrix = core::compute_yuv_matrix(core::color_space::rec709_limited);
		std::vector<uint8_t> luma(static_cast<size_t>(row_length));
		std::vector<uint8_t> chroma(static_cast<size_t>(row_length + 1));
		for (auto& b : luma) b = random.byte();
		for (auto& b : chroma) b = random.byte();
		std::vector<uint16_t> luma16(luma.size());
		std::vector<uint16_t> chroma16(chroma.size());
		for (size_t i = 0; i < luma.size(); ++i) luma16[i] = static_cast<uint16_t>((random.engine() & 0x3ff) << 6);
		for (size_t i = 0; i < chroma.size(); ++i) chroma16[i] = static_cast<uint16_t>((random.engine() & 0x3ff) << 6);

		// The row as the converter was written before it had kernels, colour by colour through to_byte.
		std::vector<uint32_t> reference(static_cast<size_t>(row_length));
		for (auto x = 0; x < row_length; ++x)
		{
			const auto norm = 1.0f / 255.0f;
			const auto y = luma[x] * norm;
			const auto u = chroma[(x >> 1) * 2] * norm;
			const auto v = chroma[(x >> 1) * 2 + 1] * norm;
			const auto& m = matrix.m;
			reference[x] = static_cast<uint32_t>(render::to_byte(m[8] * y + m[9] * u + m[10] * v + m[11])) |
			               static_cast<uint32_t>(render::to_byte(m[4] * y + m[5] * u + m[6] * v + m[7])) << 8 |
			               static_cast<uint32_t>(render::to_byte(m[0] * y + m[1] * u + m[2] * v + m[3])) << 16 |
			               0xff000000u;
		}

		for (const auto* const k : render::raster::available())
		{
			std::vector<uint32_t> converted(reference.size());
			k->nv12_row(converted.data(), luma.data(), chroma.data(), row_length, matrix.m, 1.0f / 255.0f);
			assert_equal(true, worst_channel(reference, converted) <= 1, k->name,
			             "an NV12 row converts as to_byte does");

			std::vector<uint32_t> pieces(reference.size());
			k->nv12_row(pieces.data(), luma.data(), chroma.data(), 10, matrix.m, 1.0f / 255.0f);
			k->nv12_row(pieces.data() + 10, luma.data() + 10, chroma.data() + 10, row_length - 10, matrix.m,
			            1.0f / 255.0f);
			assert_equal(true, pieces == converted, k->name, "and a row cut in two converts as one");

			std::vector<uint32_t> plain(reference.size());
			std::vector<uint32_t> wide(reference.size());
			render::raster::plain().p010_row(plain.data(), luma16.data(), chroma16.data(), row_length, matrix.m,
			                                 1.0f / 65472.0f);
			k->p010_row(wide.data(), luma16.data(), chroma16.data(), row_length, matrix.m, 1.0f / 65472.0f);
			assert_equal(true, worst_channel(plain, wide) <= 1, k->name, "a P010 row converts as plain C++ does");
		}
	}

	void should_name_the_kernels_it_runs()
	{
		const auto available = render::raster::available();
		assert_equal(true, !available.empty() && available.front() == &render::raster::plain(),
		             "plain C++ is always there, first");
		assert_equal(std::string_view(render::raster::best().name), render::software_kernels(),
		             "the renderer names the kernels it runs");
#if defined(_M_X64) || defined(__x86_64__)
		assert_equal(true, available.size() >= 2, "an x64 processor runs SSE2");
#elif defined(__aarch64__) || defined(_M_ARM64)
		assert_equal(std::string_view("NEON"), render::software_kernels(), "an AArch64 processor runs NEON");
#endif
	}
}

void register_render_raster_tests(test_registry& tests)
{
	tests.add("Should blend rows as plain kernels do"s, should_blend_rows_as_plain_kernels_do);
	tests.add("Should blend a glyph as its rows"s, should_blend_a_glyph_as_its_rows);
	tests.add("Should blend within a level of blend_over"s, should_blend_within_a_level_of_blend_over);
	tests.add("Should filter and convert as plain kernels do"s, should_filter_and_convert_as_plain_kernels_do);
	tests.add("Should name the kernels it runs"s, should_name_the_kernels_it_runs);
}
