// libdesktop-render's portable renderer tests.

#include "libdesktop/core/json.h"
#include "libdesktop/core/json_writer.h"
#include "libdesktop/render.h"
#include "libdesktop/render/software.h"
#include "test.h"

#include <clocale>
#include <format>
#include <numbers>
#include <set>

using namespace std::literals;

static_assert(!std::is_polymorphic_v<render::measure_context>);
static_assert(!std::is_polymorphic_v<render::draw_context>);
static_assert(!std::is_polymorphic_v<render::draw_context_device>);
static_assert(!std::is_polymorphic_v<render::window_device>);
static_assert(!std::is_polymorphic_v<render::software_text_engine>);

static void should_leave_colour_unchanged_when_neutral()
{
	const auto src = std::make_shared<core::surface>();
	assert_equal(true, src->alloc(16, 4, core::pixel_format::bgra8), "neutral source allocated");

	for (auto y = 0; y < 4; ++y)
	{
		auto* const row = src->pixels_line(y);

		for (auto x = 0; x < 16; ++x)
		{
			row[x * 4 + 0] = static_cast<uint8_t>(x * 17);
			row[x * 4 + 1] = static_cast<uint8_t>(255 - x * 17);
			row[x * 4 + 2] = static_cast<uint8_t>((x * 37 + y * 11) & 0xff);
			row[x * 4 + 3] = 255;
		}
	}

	const auto dst = std::make_shared<core::surface>();
	assert_equal(true, dst->alloc(16, 4, core::pixel_format::bgra8), "neutral destination allocated");

	render::color_adjust adjust;
	adjust.color_params(0, 0, 0, 0, 0, 0, 0);
	adjust.apply(src, dst->pixels(), dst->stride(), {});

	auto worst = 0;
	auto bias = 0;
	auto samples = 0;

	for (auto y = 0; y < 4; ++y)
	{
		const auto* const in = src->pixels_line(y);
		const auto* const out = dst->pixels_line(y);

		for (auto i = 0; i < 16 * 4; ++i)
		{
			const auto delta = static_cast<int>(out[i]) - static_cast<int>(in[i]);
			worst = std::max(worst, std::abs(delta));
			bias += delta;
			++samples;
		}
	}

	// One level of slack for floating point; two would hide a real curve error.
	assert_equal(true, worst <= 1, "neutral adjustment leaves the picture alone");

	// The residual must also be unbiased. A worst-case bound alone cannot see truncation, which costs
	// at most one level but costs it in the same direction on every pixel, darkening the whole picture.
	assert_equal(true, std::abs(bias) * 8 <= samples, "the neutral residual is not biased in one direction");
}

// Full desaturation is the one adjustment with an answer that can be stated exactly, so it pins the
// chroma path independently of the tone curve.
static void should_desaturate_to_grey()
{
	const auto src = std::make_shared<core::surface>();
	assert_equal(true, src->alloc(8, 1, core::pixel_format::bgra8), "chroma source allocated");

	auto* const row = src->pixels_line(0);

	for (auto x = 0; x < 8; ++x)
	{
		row[x * 4 + 0] = static_cast<uint8_t>(x * 30);
		row[x * 4 + 1] = static_cast<uint8_t>(200 - x * 20);
		row[x * 4 + 2] = static_cast<uint8_t>(40 + x * 25);
		row[x * 4 + 3] = 255;
	}

	const auto dst = std::make_shared<core::surface>();
	assert_equal(true, dst->alloc(8, 1, core::pixel_format::bgra8), "chroma destination allocated");

	render::color_adjust adjust;
	adjust.color_params(0, -1.0, 0, 0, 0, 0, 0);
	adjust.apply(src, dst->pixels(), dst->stride(), {});

	const auto* const out = dst->pixels_line(0);

	for (auto x = 0; x < 8; ++x)
	{
		const auto b = static_cast<int>(out[x * 4 + 0]);
		const auto g = static_cast<int>(out[x * 4 + 1]);
		const auto r = static_cast<int>(out[x * 4 + 2]);

		assert_equal(true, std::abs(r - g) <= 1 && std::abs(g - b) <= 1, "saturation of -1 leaves every pixel grey");
		assert_equal(255u, static_cast<uint32_t>(out[x * 4 + 3]), "alpha survives desaturation");
	}
}

// One opaque pixel through apply, answered red, green, blue.
static std::array<int, 3> grade_pixel(const render::color_adjust& adjust, const int r, const int g, const int b)
{
	const auto src = std::make_shared<core::surface>();
	const auto dst = std::make_shared<core::surface>();
	src->alloc(1, 1, core::pixel_format::bgrx8);
	dst->alloc(1, 1, core::pixel_format::bgrx8);

	auto* const in = src->pixels_line(0);
	in[0] = static_cast<uint8_t>(b);
	in[1] = static_cast<uint8_t>(g);
	in[2] = static_cast<uint8_t>(r);
	in[3] = 255;
	adjust.apply(src, dst->pixels(), dst->stride(), {});

	const auto* const out = dst->pixels_line(0);
	return {out[2], out[1], out[0]};
}

static double hue_degrees(const std::array<int, 3>& c)
{
	return std::atan2(0.8660254 * (c[1] - c[2]), c[0] - 0.5 * (c[1] + c[2])) * 180.0 / std::numbers::pi;
}

static double hsv_saturation(const std::array<int, 3>& c)
{
	const auto high = std::max({c[0], c[1], c[2]});
	return high > 0 ? (high - std::min({c[0], c[1], c[2]})) / static_cast<double>(high) : 0.0;
}

static double bt709_luma(const std::array<int, 3>& c)
{
	return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
}

// No setting can fold the curve back, which inverts contrast somewhere in the picture, or flatten a run of
// tones into black or white. A natural spline through clamped knots did both at the far end of the
// brightness and contrast sliders.
static void should_build_tone_curves_that_neither_fold_back_nor_clip()
{
	constexpr double settings[] = {-1.0, 0.0, 1.0};
	auto folded = 0;
	auto pinned = 0;

	for (const auto darks : settings)
		for (const auto midtones : settings)
			for (const auto lights : settings)
				for (const auto contrast : settings)
					for (const auto brightness : settings)
					{
						render::color_adjust adjust;
						adjust.color_params(0, 0, darks, midtones, lights, contrast, brightness);

						if (std::abs(adjust.tone(0.0)) > 1e-12 || std::abs(adjust.tone(1.0) - 1.0) > 1e-12) ++pinned;

						for (auto i = 1; i <= 1024; ++i)
						{
							const auto x = i / 1024.0;
							if (adjust.tone(x) <= adjust.tone((i - 1) / 1024.0)) ++folded;
							if (i < 1024 && (adjust.tone(x) <= 0.0 || adjust.tone(x) >= 1.0)) ++folded;
						}
					}

	assert_equal(0, pinned, "black and white stay where they are");
	assert_equal(0, folded, "every curve rises strictly, inside black and white");
}

// Vibrance weights the least saturated colours and spares skin, and never turns a hue: a negative setting
// once ran the multiplier below zero and inverted vivid colours to their complements.
static void should_vibrance_muted_colours_and_keep_every_hue()
{
	const std::array<std::array<int, 3>, 7> colours{
		{{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {0, 255, 255}, {70, 130, 220}, {100, 115, 140}, {230, 180, 150}}};

	for (const auto vibrance : {-1.0, 1.0})
	{
		render::color_adjust adjust;
		adjust.color_params(vibrance, 0, 0, 0, 0, 0, 0);

		for (const auto& c : colours)
		{
			const auto out = grade_pixel(adjust, c[0], c[1], c[2]);
			auto turn = std::abs(hue_degrees(out) - hue_degrees(c));
			turn = std::min(turn, 360.0 - turn);
			assert_equal(true, turn <= 4.0,
			             std::format("vibrance {} keeps the hue of {},{},{}", vibrance, c[0], c[1], c[2]));
		}
	}

	render::color_adjust more;
	more.color_params(1.0, 0, 0, 0, 0, 0, 0);
	const auto gain = [&](const int r, const int g, const int b)
	{
		return hsv_saturation(grade_pixel(more, r, g, b)) / hsv_saturation({r, g, b});
	};

	assert_equal(true, gain(100, 115, 140) > gain(70, 130, 220) + 0.1, "a muted colour gains more than a vivid one");
	assert_equal(true, gain(230, 180, 150) + 0.1 < gain(150, 200, 230), "skin gains less than a colour as saturated");
}

// A change of tone scales every channel by the luma's ratio, so darkening leaves a colour as saturated as it
// was instead of driving it to a clipped primary, and brightening does not wash it out.
static void should_keep_saturation_through_a_change_of_tone()
{
	const std::array foliage{60, 90, 40};

	for (const auto brightness : {-1.0, 1.0})
	{
		render::color_adjust adjust;
		adjust.color_params(0, 0, 0, 0, 0, 0, brightness);
		const auto out = grade_pixel(adjust, foliage[0], foliage[1], foliage[2]);

		assert_equal(true, std::abs(hsv_saturation(out) - hsv_saturation(foliage)) < 0.03,
		             std::format("brightness {} keeps the saturation", brightness));
		assert_equal(true,
		             brightness > 0 ? bt709_luma(out) > bt709_luma(foliage) + 40
		                            : bt709_luma(out) < bt709_luma(foliage) - 20,
		             std::format("brightness {} moves the tone", brightness));
	}
}

// White balance moves the colour, not the exposure: a neutral keeps its luma, and a highlight warmed past
// white is fitted back towards its luma, keeping its hue, rather than clipped in one channel.
static void should_keep_a_neutral_luma_through_white_balance()
{
	for (const auto temperature : {-1.0, 1.0})
	{
		for (const auto tint : {-1.0, 0.0, 1.0})
		{
			render::color_adjust adjust;
			adjust.color_params(0, 0, 0, 0, 0, 0, 0, temperature, tint);
			const auto grey = grade_pixel(adjust, 128, 128, 128);

			assert_equal(true, std::abs(bt709_luma(grey) - 128.0) <= 1.0,
			             std::format("temperature {} tint {} keeps a grey's luma", temperature, tint));
			assert_equal(true, temperature > 0 ? grey[0] > grey[2] : grey[0] < grey[2], "and warms or cools it");
		}
	}

	render::color_adjust warm;
	warm.color_params(0, 0, 0, 0, 0, 0, 0, 1.0, 0);
	const auto highlight = grade_pixel(warm, 250, 250, 250);
	assert_equal(true, std::abs(bt709_luma(highlight) - 250.0) <= 1.5, "a warmed highlight keeps its luma");
	assert_equal(true, highlight[0] >= highlight[1] && highlight[1] >= highlight[2] && highlight[0] > highlight[2],
	             "and its warmth, fitted below white");
}

// A wide picture is graded at its own precision: neutral settings leave every sixteen-bit value where it was,
// and a steep curve over a smooth ramp keeps far more distinct tones than a byte can hold.
static void should_grade_sixteen_bit_pictures_at_their_own_precision()
{
	constexpr auto width = 4096;
	const auto src = std::make_shared<core::surface>();
	const auto dst = std::make_shared<core::surface>();
	assert_equal(true, src->alloc(width, 1, core::pixel_format::rgbx16) != nullptr, "wide ramp allocated");
	assert_equal(true, dst->alloc(width, 1, core::pixel_format::rgbx16) != nullptr, "wide result allocated");

	auto* const ramp = std::bit_cast<uint16_t*>(src->pixels_line(0));
	for (auto x = 0; x < width; ++x)
	{
		ramp[x * 4 + 0] = ramp[x * 4 + 1] = ramp[x * 4 + 2] = static_cast<uint16_t>(x * 16);
		ramp[x * 4 + 3] = 0xffff;
	}

	render::color_adjust neutral;
	neutral.color_params(0, 0, 0, 0, 0, 0, 0);
	assert_equal(true, neutral.apply(src, dst->pixels(), dst->stride(), {}), "a wide picture is graded");

	const auto* const out = std::bit_cast<const uint16_t*>(dst->pixels_line(0));
	auto worst = 0;
	for (auto i = 0; i < width * 4; ++i) worst = std::max(worst, std::abs(out[i] - ramp[i]));
	assert_equal(0, worst, "neutral settings leave sixteen bits alone");

	render::color_adjust steep;
	steep.color_params(0, 0, 0, 0, 0, 1.0, 0);
	steep.apply(src, dst->pixels(), dst->stride(), {});

	std::set<uint16_t> tones;
	for (auto x = 0; x < width; ++x) tones.insert(out[x * 4]);
	assert_equal(true, tones.size() > 1000, "a steep curve keeps more tones than a byte holds");
}

// The software renderer grades with the template apply saves with, so the two agree within a level - for a
// byte source, and for a wide one, which it samples at its own sixteen bits.
static void should_grade_the_software_preview_as_apply_saves()
{
	render::color_adjust adjust;
	adjust.color_params(0.6, 0.3, -0.4, 0.2, 0.5, 0.7, -0.3, 0.4, -0.2);
	render::texture_transform transform;
	adjust.populate_texture_transform(transform);

	constexpr auto side = 16;
	const auto src = std::make_shared<core::surface>();
	assert_equal(true, src->alloc(side, side, core::pixel_format::bgrx8) != nullptr, "source allocated");

	for (auto y = 0; y < side; ++y)
	{
		auto* const row = src->pixels_line(y);
		for (auto x = 0; x < side; ++x)
		{
			row[x * 4 + 0] = static_cast<uint8_t>(x * 16);
			row[x * 4 + 1] = static_cast<uint8_t>(y * 16);
			row[x * 4 + 2] = static_cast<uint8_t>((x * 37 + y * 53) & 0xff);
			row[x * 4 + 3] = 255;
		}
	}

	for (const auto wide : {false, true})
	{
		const auto source = wide ? core::to_16_bit(src) : core::const_surface_ptr(src);
		const auto saved = std::make_shared<core::surface>();
		assert_equal(true, saved->alloc(side, side, source->format()) != nullptr, "saved result allocated");
		adjust.apply(source, saved->pixels(), saved->stride(), {});
		const auto expected = core::to_8_bit(saved);

		core::surface target;
		assert_equal(true, target.alloc(side, side, core::pixel_format::bgra8) != nullptr, "preview allocated");
		target.make_blank();
		const render::software_canvas canvas(target);
		canvas.blit_quad(*source, core::recti(0, 0, side, side), core::quadd(core::sizei{side, side}), 1.0f,
		                 render::texture_sampler::point, false, &transform);

		auto worst = 0;
		for (auto y = 0; y < side; ++y)
		{
			for (auto i = 0; i < side * 4; i += 4)
			{
				for (auto c = 0; c < 3; ++c)
				{
					worst = std::max(worst, std::abs(target.pixels_line(y)[i + c] - expected->pixels_line(y)[i + c]));
				}
			}
		}

		assert_equal(true, worst <= 1, std::format("the {} preview matches the saved grade", wide ? "wide" : "byte"));
	}
}

// A scene draws its vertices by reference, so rectangles updated after it was recorded are what the
// next present shows - each update in place of the last - with nothing recorded again.
static void should_present_vertex_rectangles_updated_after_the_scene()
{
	constexpr core::sizei extent{48, 32};
	const auto target = render::create_memory_present_target();
	const auto renderer = render::create_software_draw_context(nullptr, target, render::default_font_size);

	const auto shade = [&](const int x, const int y)
	{
		const auto buffer = target->acquire_buffer(extent);
		const auto* const p = buffer.bits + y * buffer.stride + x * 4;
		return core::rgb(p[2], p[1], p[0]);
	};

	const auto verts = renderer->create_vertices();
	const render::vertex_rect red[] = {{core::recti(4, 4, 20, 12), core::color(1.0f, 0.0f, 0.0f, 1.0f)}};
	const render::vertex_rect blue[] = {{core::recti(28, 16, 40, 28), core::color(0.0f, 0.0f, 1.0f, 1.0f)}};

	renderer->begin_draw(extent, render::default_font_size, {});
	renderer->clear(core::color(0.0f, 0.0f, 0.0f, 1.0f));
	verts->update_rects(red);
	renderer->draw_vertices(verts);
	renderer->render();

	assert_equal(core::rgb(255, 0, 0), shade(10, 8), "the rectangle is drawn");
	assert_equal(core::rgb(0, 0, 0), shade(30, 20), "and nothing beside it");

	verts->update_rects(blue);
	renderer->reset_damage();
	renderer->render();

	assert_equal(core::rgb(0, 0, 255), shade(30, 20), "a re-present shows the rectangle updated since");
	assert_equal(core::rgb(0, 0, 0), shade(10, 8), "in place of the one before");

	verts->update_rects({});
	renderer->reset_damage();
	renderer->render();

	assert_equal(core::rgb(0, 0, 0), shade(30, 20), "and an empty update draws nothing");
}

// The probe draws into buffers of several megabytes, so the tests that read it share one run.
static const render::software_present_probe& present_probe()
{
	static const auto probe = render::probe_software_present();
	return probe;
}

// One begin, one present and one end a frame, however many bands it is replayed in, so a window never shows a frame
// half drawn; and only of what was repainted.
static void should_present_a_frame_once_and_only_its_damage()
{
	const auto& probe = present_probe();

	assert_equal(1, probe.presents_begun, "a frame begins presenting once");
	assert_equal(1, probe.presents, "presents once");
	assert_equal(1, probe.presents_ended, "and ends presenting once");
	assert_equal(true, probe.presented_the_damage, "and what it presents is the damage it repainted");
}

// The buffer keeps its pixels from one frame to the next, so a partial repaint has only its damage to write.
static void should_keep_the_pixels_outside_the_damage()
{
	assert_equal(true, present_probe().kept_pixels_outside_damage,
	             "a partial repaint draws its damage and leaves the rest");
}

// A drag of the window's edge: the buffer covers the client to its edges, and is not made again at every step.
static void should_hold_a_buffer_across_a_resize_drag()
{
	const auto& probe = present_probe();

	assert_equal(0, probe.reallocations_growing_within_step, "a client grown within its buffer keeps it");
	assert_equal(0, probe.reallocations_shrinking_a_little, "and one shrunk a little");
	assert_equal(1, probe.reallocations_shrinking_to_half, "a client under half of it is worth a smaller one");
	assert_equal(1, probe.reallocations_growing_past_buffer, "and one grown past it needs a larger");
	assert_equal(true, probe.grown_buffer_pixels >= probe.grown_client_pixels, "the buffer is as large as the client");
	assert_equal(probe.grown_client_pixels, probe.grown_writable_pixels, "which is writable to its new edges");
}

// A buffer the target has replaced holds nothing of the last frame, so what the damage leaves out is drawn too.
static void should_repaint_the_whole_client_into_a_fresh_buffer()
{
	assert_equal(true, present_probe().repainted_client_into_fresh_buffer,
	             "a fresh buffer is presented whole, whatever damage the frame was asked for");
}

// The damage is repainted from the neutral shade where the scene draws nothing, so the last frame cannot show
// through it; outside the damage the last frame stands and nothing new is drawn.
static void should_repaint_the_damage_over_the_neutral_shade()
{
	constexpr core::sizei extent{80, 48};
	const auto target = render::create_memory_present_target();
	const auto renderer = render::create_software_draw_context(nullptr, target, render::default_font_size);
	const auto red = core::color(1.0f, 0.0f, 0.0f, 1.0f);
	const auto blue = core::color(0.0f, 0.0f, 1.0f, 1.0f);
	const auto grey = render::to_byte(render::scene_clear_shade);

	const auto shade = [&](const int x, const int y)
	{
		const auto buffer = target->acquire_buffer(extent);
		const auto* const p = buffer.bits + y * buffer.stride + x * 4;
		return core::rgb(p[2], p[1], p[0]);
	};

	renderer->begin_draw(extent, render::default_font_size, {});
	renderer->draw_rect(core::recti(10, 10, 40, 30), red);
	renderer->render();

	assert_equal(core::rgb(255, 0, 0), shade(20, 20), "the rectangle is drawn");
	assert_equal(core::rgb(grey, grey, grey), shade(60, 40), "over the neutral shade");

	renderer->begin_draw(extent, render::default_font_size, core::recti(0, 0, 30, 48));
	renderer->draw_rect(core::recti(50, 10, 70, 30), blue);
	renderer->render();

	assert_equal(core::rgb(grey, grey, grey), shade(20, 20), "the damage is repainted without it");
	assert_equal(core::rgb(255, 0, 0), shade(35, 20), "and what lay outside the damage stays");
	assert_equal(core::rgb(grey, grey, grey), shade(60, 20), "with nothing drawn there");
}

namespace
{
	// A text engine that draws nothing and keeps the clip of each call, which a command over the whole frame
	// gets once for every band the frame is replayed in.
	struct clip_recorder final
	{
		std::vector<core::recti>& clips;

		explicit clip_recorder(std::vector<core::recti>& out) : clips(out) {}

		void base_font_size(int) {}

		core::sizei measure_text(std::string_view, render::font_face, render::text_style, int, int) { return {}; }

		int text_line_height(render::font_face) { return 0; }

		int text_baseline(render::font_face) { return 0; }

		render::text_layout_ptr create_text_layout(render::font_face) { return nullptr; }

		void draw_text(render::text_bg_fn, render::software_canvas& canvas, std::string_view, core::recti,
		               render::font_face, render::text_style, core::color, core::color)
		{
			clips.push_back(canvas._clip);
		}

		void draw_text(render::text_bg_fn, render::software_canvas& canvas, std::string_view,
		               std::span<const render::text_highlight_t>, core::recti, render::font_face, render::text_style,
		               core::color, core::color)
		{
			clips.push_back(canvas._clip);
		}

		void draw_text(render::text_bg_fn, render::software_canvas& canvas, const render::text_layout_ptr&, core::recti,
		               core::color, core::color)
		{
			clips.push_back(canvas._clip);
		}
	};

	// The clip of every band a frame repainting damage was replayed in.
	std::vector<core::recti> replayed_bands(const core::sizei extent, const core::recti damage)
	{
		std::vector<core::recti> clips;
		auto recorder = render::make_software_text_engine<clip_recorder>(clips);
		const auto ctx = render::create_software_draw_context(std::move(recorder),
		                                                      render::create_memory_present_target(),
		                                                      render::default_font_size);

		// A new buffer is painted whole whatever the damage, so the frame that is asked about comes second.
		ctx->begin_draw(extent, render::default_font_size, {});
		ctx->render();

		ctx->begin_draw(extent, render::default_font_size, damage);
		ctx->draw_text("band", core::recti(extent), render::font_face::dialog, render::text_style::single_line,
		               core::color(1.0f, 1.0f, 1.0f, 1.0f), {});
		ctx->render();
		return clips;
	}

	// Whether the bands lie one after another from the top of the damage to its bottom, across its width and each
	// no taller than rows.
	bool tile_the_damage(const std::vector<core::recti>& bands, const core::recti damage, const int rows)
	{
		auto result = !bands.empty() && bands.front().top == damage.top && bands.back().bottom == damage.bottom;

		for (size_t i = 0; i < bands.size(); ++i)
		{
			result = result && bands[i].left == damage.left && bands[i].right == damage.right &&
			         bands[i].height() > 0 && bands[i].height() <= rows &&
			         (i == 0 || bands[i].top == bands[i - 1].bottom);
		}

		return result;
	}
}

// A frame is replayed a band of rows at a time, which tile its damage from the top: a frame that fits a band is
// replayed whole, and one of megabytes in several.
static void should_replay_a_frame_in_bands_that_tile_its_damage()
{
	constexpr core::sizei extent{120, 100};
	const core::recti damage(10, 13, 110, 90);

	{
		render::test_set_software_band_rows(20);
		const core::scope_exit restore([] { render::test_set_software_band_rows(0); });

		const auto bands = replayed_bands(extent, damage);
		assert_equal(4, static_cast<int>(bands.size()), "77 rows of damage are four bands of up to 20");
		assert_equal(true, tile_the_damage(bands, damage, 20), "one after another from the top of the damage");
	}

	const auto whole = replayed_bands(extent, damage);
	assert_equal(true, whole.size() == 1 && whole.front() == damage, "a frame that fits a band is replayed whole");

	const core::recti large_damage(40, 60, 1880, 1000);
	const auto several = replayed_bands({1920, 1080}, large_damage);
	assert_equal(true, several.size() > 1, "a frame of megabytes is replayed in bands");
	assert_equal(true, tile_the_damage(several, large_damage, INT_MAX), "which tile its damage too");
}

namespace
{
	// A picture to draw: translucent where it fades, so a blend shows if it is made twice.
	render::texture_ptr make_banding_texture(render::draw_context_device& dc, const int shift)
	{
		const auto surface = std::make_shared<core::surface>();
		auto* const pixels = surface->alloc(30, 30, core::pixel_format::bgra8, core::orientation::top_left);
		if (!pixels) return nullptr;

		for (auto y = 0; y < 30; ++y)
		{
			auto* const row = pixels + static_cast<ptrdiff_t>(y) * surface->stride();

			for (auto x = 0; x < 30; ++x)
			{
				row[x * 4 + 0] = static_cast<uint8_t>(x * 8 + shift);
				row[x * 4 + 1] = static_cast<uint8_t>(y * 8);
				row[x * 4 + 2] = static_cast<uint8_t>((x ^ y) * 7 + shift);
				row[x * 4 + 3] = static_cast<uint8_t>(255 - y * 5);
			}
		}

		const auto texture = dc.create_texture();
		texture->update(core::const_surface_ptr(surface));
		return texture;
	}

	// One of every kind of command, laid across rows so that a band's edge cuts through each of them.
	void draw_banding_scene(render::draw_context_device& dc, const render::texture_ptr& flat,
	                        const render::texture_ptr& rotated, const render::vertices_ptr& bars,
	                        const bool opens_with_clear)
	{
		const auto colour = [](const float r, const float g, const float b, const float a)
		{
			return core::color(r, g, b, a);
		};

		if (opens_with_clear) dc.clear(colour(0.1f, 0.2f, 0.3f, 1.0f));

		dc.draw_rect(core::recti(5, 5, 145, 105), colour(0.9f, 0.5f, 0.1f, 0.5f));
		dc.draw_rounded_rect(core::recti(10, 12, 80, 60), colour(0.2f, 0.8f, 0.4f, 0.8f), 8);
		dc.fill_ellipse(core::recti(60, 30, 140, 90), colour(0.3f, 0.3f, 1.0f, 0.6f));
		dc.draw_ellipse(core::recti(20, 40, 100, 100), colour(1.0f, 1.0f, 0.0f, 1.0f), 3.0);
		dc.draw_line({2.5, 3.5}, {147.0, 107.25}, colour(1.0f, 1.0f, 1.0f, 1.0f), 3.0);

		const std::array<core::pointd, 5> zigzag{
			{{8.0, 100.0}, {40.5, 70.0}, {70.0, 104.5}, {100.0, 60.0}, {142.0, 98.0}}};
		dc.draw_polyline(zigzag, colour(0.9f, 0.9f, 0.2f, 0.8f), 2.0);

		const std::array<core::pointd, 5> outline{
			{{75.0, 8.0}, {140.0, 40.0}, {120.0, 100.0}, {40.0, 95.0}, {12.0, 45.0}}};
		dc.draw_polygon(outline, {.fill = render::paint::radial({75.0, 55.0}, 60.0, colour(1.0f, 0.2f, 0.1f, 1.0f),
		                                                        colour(0.1f, 0.4f, 0.9f, 0.3f)),
		                          .border = colour(1.0f, 1.0f, 1.0f, 0.9f),
		                          .border_width = 3.0});
		dc.draw_border(core::recti(40, 25, 110, 85), core::recti(30, 18, 120, 92), colour(0.9f, 0.3f, 0.1f, 0.9f),
		               colour(0.1f, 0.5f, 0.9f, 0.3f));

		{
			const render::scoped_clip clip(dc, core::recti(20, 20, 130, 80));
			dc.draw_rect(core::recti(0, 0, 150, 110), colour(0.0f, 0.0f, 0.0f, 0.3f));
			dc.fill_ellipse(core::recti(30, 10, 120, 100), colour(1.0f, 0.4f, 0.8f, 0.5f));
		}

		dc.draw_texture(flat, core::recti(15, 15, 75, 75), 0.9f, render::texture_sampler::bilinear);

		core::quadd quad;
		quad[0] = {90.5, 12.25};
		quad[1] = {138.75, 31.5};
		quad[2] = {120.25, 89.75};
		quad[3] = {73.0, 70.5};
		dc.draw_texture(rotated, quad, core::recti(0, 0, 30, 30), 0.8f, render::texture_sampler::bicubic);

		const render::vertex_rect rects[] = {{core::recti(18, 8, 30, 98), colour(0.9f, 0.2f, 0.2f, 1.0f)},
		                                     {core::recti(34, 28, 46, 98), colour(0.2f, 0.9f, 0.2f, 1.0f)},
		                                     {core::recti(50, 48, 62, 98), colour(0.2f, 0.2f, 0.9f, 1.0f)}};
		bars->update_bars(rects);
		dc.draw_vertices(bars);

		dc.draw_text("Banded text over bands", core::recti(8, 38, 142, 72), render::font_face::dialog,
		             render::text_style::single_line_center, colour(1.0f, 1.0f, 1.0f, 1.0f),
		             colour(0.0f, 0.0f, 0.5f, 0.5f));
	}

	std::vector<uint8_t> client_pixels(const render::software_present_target_ptr& target, const core::sizei extent)
	{
		const auto buffer = target->acquire_buffer(extent);
		std::vector<uint8_t> pixels;

		for (auto y = 0; y < extent.cy; ++y)
		{
			const auto* const row = buffer.bits + static_cast<ptrdiff_t>(y) * buffer.stride;
			pixels.insert(pixels.end(), row, row + static_cast<ptrdiff_t>(extent.cx) * 4);
		}

		return pixels;
	}

	// Two frames - the whole client, then damage over it that opens with no clear - through a context that replays
	// them rows at a time, on as many threads, and the client's pixels after.
	std::vector<uint8_t> banded_frames(const int rows, const core::sizei extent, const core::recti damage,
	                                   const int threads = 1)
	{
		render::test_set_software_band_rows(rows);
		render::test_set_software_threads(threads);
		const core::scope_exit restore([]
		{
			render::test_set_software_band_rows(0);
			render::test_set_software_threads(0);
		});

		const auto target = render::create_memory_present_target();
		const auto ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size),
		                                                      target, render::default_font_size);
		const auto flat = make_banding_texture(*ctx, 0);
		const auto rotated = make_banding_texture(*ctx, 90);
		const auto bars = ctx->create_vertices();
		if (!flat || !rotated) return {};

		ctx->begin_draw(extent, render::default_font_size, {});
		draw_banding_scene(*ctx, flat, rotated, bars, true);
		ctx->render();

		ctx->begin_draw(extent, render::default_font_size, damage);
		draw_banding_scene(*ctx, rotated, flat, bars, false);
		ctx->render();

		return client_pixels(target, extent);
	}

	int differing_pixels(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
	{
		if (a.size() != b.size()) return INT_MAX;
		auto differing = 0;
		for (size_t i = 0; i < a.size(); i += 4)
			if (memcmp(a.data() + i, b.data() + i, 4) != 0) ++differing;
		return differing;
	}
}

// Every primitive treats the clip as a write mask, so a frame replayed in bands draws what one replay does: a band's
// edge cuts fills, lines, shapes, clips, pictures and text exactly where the whole would, a blend is made once, and
// the neutral shade under a scene that opens with no clear is laid in every band.
static void should_draw_a_frame_in_bands_exactly_as_in_one()
{
	constexpr core::sizei extent{150, 110};
	const core::recti damage(12, 17, 140, 95);

	const auto one = banded_frames(1 << 20, extent, damage);
	const auto bands = banded_frames(9, extent, damage);
	const auto shared = banded_frames(9, extent, damage, 4);

	assert_equal(true, one.size() == static_cast<size_t>(extent.cx) * extent.cy * 4, "the frame is drawn");
	if (bands.size() != one.size()) return;

	std::set<uint32_t> colours;

	for (size_t i = 0; i < one.size(); i += 4)
	{
		uint32_t colour = 0;
		memcpy(&colour, one.data() + i, 4);
		colours.insert(colour);
	}

	assert_equal(true, colours.size() > 200, "in many colours");
	assert_equal(0, differing_pixels(one, bands), "pixels differ between a frame in bands and in one");
	assert_equal(0, differing_pixels(one, shared), "or between bands shared between threads and one");
}

// Text the damage misses is not laid out as it is recorded, yet a redraw reaching it draws it - through the engine as
// the bands replay - exactly as text laid out when recorded draws.
static void should_draw_text_the_damage_missed_when_a_redraw_reaches_it()
{
	constexpr core::sizei extent{240, 80};
	const auto target = render::create_memory_present_target();
	const auto ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size), target,
	                                                      render::default_font_size);
	const render::text_highlight_t red{6, 5, core::color(1.0f, 0.0f, 0.0f, 1.0f)};

	const auto frame = [&](const core::recti damage)
	{
		ctx->begin_draw(extent, render::default_font_size, damage);
		ctx->clear(core::color(0.1f, 0.1f, 0.1f, 1.0f));
		ctx->draw_text("Hello there", {red}, core::recti(40, 10, 200, 40), render::font_face::dialog,
		               render::text_style::single_line_center, core::color(1.0f, 1.0f, 1.0f, 1.0f),
		               core::color(0.0f, 0.0f, 0.6f, 0.5f));
		ctx->draw_text("Wrapped onto a second line", core::recti(20, 44, 120, 80), render::font_face::dialog,
		               render::text_style::multiline, core::color(1.0f, 1.0f, 0.5f, 1.0f), {});
		ctx->render();
	};

	frame({});
	const auto placed = client_pixels(target, extent);

	frame(core::recti(220, 0, 240, 8));
	ctx->reset_damage({});
	ctx->render();
	const auto drawn = client_pixels(target, extent);

	auto lit = 0;
	for (size_t i = 0; i < placed.size(); i += 4)
		if (placed[i + 1] > 128) ++lit;

	assert_equal(true, lit > 80, "the text is drawn");
	assert_equal(0, differing_pixels(placed, drawn), "pixels differ between text laid out and drawn as replayed");
}

// Two frames of text drawn by a software context, which counts them.
constexpr core::sizei counted_extent{200, 120};

static void draw_counted_frames()
{
	const auto target = render::create_memory_present_target();
	const auto ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size), target,
	                                                      render::default_font_size);

	for (auto i = 0; i < 2; ++i)
	{
		ctx->begin_draw(counted_extent, render::default_font_size, {});
		ctx->clear(core::color(0.0f, 0.0f, 0.0f, 1.0f));
		ctx->draw_text("Counted", core::recti(10, 10, 190, 50), render::font_face::dialog,
		               render::text_style::single_line, core::color(1.0f, 1.0f, 1.0f, 1.0f), {});
		ctx->render();
	}
}

// Each frame the software renderer draws is counted, and every counter reads out as one JSON object.
static void should_count_what_the_software_renderer_draws()
{
	const auto frames = render::software_perf.frames.load();
	const auto pixels = render::software_perf.pixels.load();
	const auto text_draws = render::software_perf.text_draws.load();

	draw_counted_frames();

	assert_equal(frames + 2, render::software_perf.frames.load(), "a frame counted each render");
	assert_equal(pixels + 2 * counted_extent.cx * counted_extent.cy, render::software_perf.pixels.load(),
	             "and its pixels");
	assert_equal(text_draws + 2, render::software_perf.text_draws.load(), "and its text");
	assert_equal(true, render::software_perf.glyph_hits.load() > 0, "drawn again from the glyph cache");

	core::json::writer writer;
	render::write_counters(writer);
	rapidjson::Document json;
	json.Parse(writer.str().c_str());
	assert_equal(false, json.HasParseError(), "the counters read out as JSON");
	if (json.HasParseError() || !json.IsObject()) return;

	assert_equal(true, json.HasMember("ui") && json.HasMember("gpu") && json.HasMember("software"),
	             "with the interface's, the GPU's and the software renderer's");
	if (!json.HasMember("software") || !json["software"].HasMember("frames")) return;
	assert_equal(true, json["software"]["frames"].GetUint64() >= frames + 2, "the frames among them");
	assert_equal(false, render::counters_summary().empty(), "and as lines for the log");
}

// What rendering cost is the rows of one table, which an application's own report takes whole and the log's lines at
// the end are, a line a row: each row's runs and times are the counters', and a row has no time it did not count.
static void should_give_what_rendering_cost_as_the_rows_of_a_table()
{
	draw_counted_frames();

	const auto rows = render::counter_rows();
	const auto find = [&rows](const std::string_view area, const std::string_view operation)
	{
		const auto found = std::ranges::find_if(rows, [&](const render::counter_row& row)
		{ return row.area == area && row.operation == operation; });
		return found == rows.end() ? nullptr : &*found;
	};

	const auto& s = render::software_perf;
	const auto* const frame = find("Software", "Frame");
	assert_equal(true, frame != nullptr, "the software renderer's frames are a row");
	if (!frame) return;
	assert_equal(s.frames.load(), frame->runs.value_or(0), "its runs the frames");
	assert_equal(s.render_us.load(), frame->total_us.value_or(0), "its time theirs");
	assert_equal(uint64_t{s.render_max_us.load()}, frame->max_us.value_or(0), "and its longest the longest frame");

	const auto* const raster = find("Software", "Raster");
	assert_equal(true, raster && raster->total_us == s.raster_us.load() && !raster->max_us,
	             "a frame's raster is timed in all, with no longest counted");
	const auto* const caches = find("Software", "Text caches");
	assert_equal(true, caches && !caches->runs && !caches->total_us && !caches->max_us && !caches->detail.empty(),
	             "the caches' hits are a row with neither runs nor times");
	assert_equal(true, find("UI", "Idle drain") != nullptr, "the UI thread's rows are there too");
	assert_equal(render::gpu_perf.frames.load() != 0, find("GPU", "Submit") != nullptr,
	             "and Direct3D's are there where it drew");

	const auto lines = render::counters_summary();
	assert_equal(rows.size(), lines.size(), "the log's lines are the rows");
	const auto frame_line = std::ranges::find_if(lines, [](const std::string& line)
	{ return line.starts_with("Software Frame: "); });
	assert_equal(true, frame_line != lines.end() && frame_line->ends_with(frame->detail),
	             "a line a row, its detail last");
}

namespace
{
	std::vector<std::string> heard_at_exit;

	void hear_at_exit(const std::string_view line)
	{
		if (line.contains("perf render")) heard_at_exit.emplace_back(line);
	}
}

// An application that writes the rows into a report of its own turns off the lines the log is given at the end, so
// the log says what rendering cost once.
static void should_leave_the_exit_lines_to_an_application_that_reports_them()
{
	draw_counted_frames();
	heard_at_exit.clear();
	core::set_log_observer(&hear_at_exit);
	const core::scope_exit restore([]
	{
		core::set_log_observer(nullptr);
		render::report_counters_at_exit(true);
	});

	render::report_counters_at_exit(false);
	render::test_log_counters_at_exit();
	assert_equal(true, heard_at_exit.empty(), "turned off, the end logs nothing of rendering");

	render::report_counters_at_exit(true);
	render::test_log_counters_at_exit();
	assert_equal(render::counter_rows().size(), heard_at_exit.size(), "left on, it logs a line a row");
}

// A subtitle's text: its runs in their own colours over one outline, in straight alpha, so it draws over any
// picture at any scale.
static void should_render_styled_text_with_its_outline()
{
	render::styled_text text;
	text.runs = {{"Red ", false, false, 0xFF0000FFu}, {"white", true, true, 0xFFFFFFFFu}};
	text.font_px = 40.0f;
	text.outline_px = 3.0f;
	text.outline_color = 0xFF000000u;

	const auto surface = render::render_styled_text(text);
	assert_equal(true, surface != nullptr, "the text is drawn");
	if (!surface) return;

	assert_equal(true, surface->width() > 80u && surface->height() >= 40u, "into a block that holds it");

	auto red = 0;
	auto white = 0;
	auto outline = 0;
	auto clear = 0;

	for (auto y = 0; y < static_cast<int>(surface->height()); ++y)
	{
		const auto* const line = surface->pixels_line(y);

		for (auto x = 0; x < static_cast<int>(surface->width()); ++x)
		{
			const auto* const p = line + x * 4;
			const auto b = p[0];
			const auto g = p[1];
			const auto r = p[2];
			const auto a = p[3];

			if (a == 0) ++clear;
			else if (a == 255 && r > 200 && g < 60 && b < 60) ++red;
			else if (a == 255 && r > 200 && g > 200 && b > 200) ++white;
			else if (a == 255 && r < 40 && g < 40 && b < 40) ++outline;
		}
	}

	assert_equal(true, red > 20, "the first run in its colour");
	assert_equal(true, white > 20, "the second in its own");
	assert_equal(true, outline > 20, "around them, the outline");
	assert_equal(true, clear > 0, "and clear around that");

	// Straight alpha: a faint edge keeps its colour rather than darkening towards black.
	auto faint_bright = 0;

	for (auto y = 0; y < static_cast<int>(surface->height()); ++y)
	{
		const auto* const line = surface->pixels_line(y);

		for (auto x = 0; x < static_cast<int>(surface->width()); ++x)
		{
			const auto* const p = line + x * 4;
			if (p[3] > 0 && p[3] < 128 && (p[0] > 128 || p[1] > 128 || p[2] > 128)) ++faint_bright;
		}
	}

	text.outline_px = 0.0f;
	const auto unoutlined = render::render_styled_text(text);
	assert_equal(true, unoutlined != nullptr, "text with no outline");

	if (unoutlined)
	{
		for (auto y = 0; y < static_cast<int>(unoutlined->height()); ++y)
		{
			const auto* const line = unoutlined->pixels_line(y);

			for (auto x = 0; x < static_cast<int>(unoutlined->width()); ++x)
			{
				const auto* const p = line + x * 4;
				if (p[3] > 0 && p[3] < 128 && (p[0] > 128 || p[1] > 128 || p[2] > 128)) ++faint_bright;
			}
		}
	}

	assert_equal(true, faint_bright > 0, "a glyph's soft edge keeps its colour: the alpha is straight");

	text.runs = {{"  \n ", false, false, 0xFFFFFFFFu}};
	assert_equal(true, render::render_styled_text(text) == nullptr, "blank text draws nothing");

	text.runs = {{"Text", false, false, 0xFFFFFFFFu}};
	text.font_px = 0.5f;
	assert_equal(true, render::render_styled_text(text) == nullptr, "nor does text too small to see");
}

// The platform's text engine lays text out by one set of rules on every platform: a line measures one
// line height, longer text measures wider, whitespace that ends a line counts, a line break or wrapping adds
// lines, and a layout's offsets advance along the text to its end.
static void should_measure_text_by_one_set_of_rules()
{
	constexpr auto face = render::font_face::dialog;

	const auto engine = render::create_text_engine(render::default_font_size);
	assert_equal(true, engine != nullptr, "the platform has a text engine");
	if (!engine) return;

	const auto near = [](const int a, const int b)
	{
		return std::abs(a - b) <= 1;
	};
	const auto line = engine->text_line_height(face);
	assert_equal(true, line >= render::default_font_size && line <= render::default_font_size * 2,
	             "a line is a little over the font size");

	const auto one = engine->measure_text("Ag", face, render::text_style::single_line, 1000, 0);
	assert_equal(true, near(line, one.cy), "one line measures one line height");
	assert_equal(true, one.cx > 0, "and has a width");

	const auto longer = engine->measure_text("Agreeable text", face, render::text_style::single_line, 1000, 0);
	assert_equal(true, longer.cx > one.cx, "longer text measures wider");
	assert_equal(true, near(line, longer.cy), "on the same one line");

	const auto spaced = engine->measure_text("Ag  ", face, render::text_style::single_line, 1000, 0);
	assert_equal(true, spaced.cx > one.cx, "whitespace that ends a line is measured");

	const auto two = engine->measure_text("Ag\nAg", face, render::text_style::single_line, 1000, 0);
	assert_equal(true, near(line * 2, two.cy), "a line break adds a line");

	constexpr auto words = "one two three four five six seven eight nine ten";
	const auto wrapped = engine->measure_text(words, face, render::text_style::multiline, longer.cx, 0);
	assert_equal(true, wrapped.cy >= line * 2 - 1, "multiline text wraps to its width");
	assert_equal(true, wrapped.cx <= longer.cx, "and keeps within it");
	const auto unwrapped = engine->measure_text(words, face, render::text_style::single_line, longer.cx, 0);
	assert_equal(true, near(line, unwrapped.cy), "single line text does not wrap");
	assert_equal(true, unwrapped.cx > longer.cx, "and is as wide as it is");

	assert_equal(true, engine->measure_text("", face, render::text_style::single_line, 1000, 0) == core::sizei{},
	             "nothing measures nothing");

	const auto layout = engine->create_text_layout(face);
	assert_equal(true, layout != nullptr, "a layout");
	if (!layout) return;

	layout->update("abc", render::text_style::single_line);
	const auto xs = layout->offset_xs({0, 1, 2, 3}, 1000);
	assert_equal(4u, static_cast<uint32_t>(xs.size()), "an x for every offset");
	if (xs.size() != 4) return;

	assert_equal(0, xs[0], "the first at the start");
	assert_equal(true, xs[1] > xs[0] && xs[2] > xs[1] && xs[3] > xs[2], "each later one further along");
	assert_equal(true, near(xs[3], layout->measure_text(1000, 1000).cx), "and the last at the text's end");

	const auto unspaced = layout->measure_text(1000, 1000).cx;
	layout->update("abc  ", render::text_style::single_line);
	assert_equal(true, layout->measure_text(1000, 1000).cx > unspaced, "a layout measures the whitespace ending it");
}

// Text drawn through a software context lands inside its box, centred where its style centres it, and a
// highlight colours the characters it covers.
static void should_draw_text_inside_its_box()
{
	constexpr core::sizei extent{240, 80};
	const auto target = render::create_memory_present_target();
	const auto ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size), target,
	                                                      render::default_font_size);
	const core::recti box(40, 20, 200, 60);

	const auto draw = [&](const std::vector<render::text_highlight_t>& highlights)
	{
		ctx->begin_draw(extent, render::default_font_size, {});
		ctx->clear(core::color(0.0f, 0.0f, 0.0f, 1.0f));
		ctx->draw_text("Hello there", highlights, box, render::font_face::dialog,
		               render::text_style::single_line_center, core::color(1.0f, 1.0f, 1.0f, 1.0f), {});
		ctx->render();
	};

	draw({});

	auto buffer = target->acquire_buffer(extent);
	core::recti ink(INT_MAX, INT_MAX, INT_MIN, INT_MIN);
	auto inside = 0;
	auto outside = 0;

	for (auto y = 0; y < extent.cy; ++y)
	{
		for (auto x = 0; x < extent.cx; ++x)
		{
			const auto* const p = buffer.bits + y * buffer.stride + x * 4;
			if (p[1] < 128) continue;

			if (box.contains({x, y})) ++inside;
			else ++outside;

			ink.left = std::min(ink.left, x);
			ink.top = std::min(ink.top, y);
			ink.right = std::max(ink.right, x + 1);
			ink.bottom = std::max(ink.bottom, y + 1);
		}
	}

	assert_equal(true, inside > 40, "the text is drawn");
	assert_equal(0, outside, "inside its box");
	assert_equal(true, std::abs(ink.center().x - box.center().x) <= 3, "centred across it");
	assert_equal(true, std::abs(ink.center().y - box.center().y) <= 6, "and down it");

	const render::text_highlight_t red{6, 5, core::color(1.0f, 0.0f, 0.0f, 1.0f)};
	draw({red});
	buffer = target->acquire_buffer(extent);

	auto reds = 0;
	auto whites = 0;

	for (auto y = box.top; y < box.bottom; ++y)
	{
		for (auto x = box.left; x < box.right; ++x)
		{
			const auto* const p = buffer.bits + y * buffer.stride + x * 4;
			if (p[2] > 160 && p[1] < 80) ++reds;
			else if (p[2] > 160 && p[1] > 160) ++whites;
		}
	}

	assert_equal(true, reds > 10, "a highlight colours the word it covers");
	assert_equal(true, whites > 10, "and leaves the rest in the text's colour");
}

// A family each platform's build machines have, and one no system has.
#ifdef _WIN32
static constexpr std::string_view installed_font_family = "Arial";
#elif defined(__APPLE__)
static constexpr std::string_view installed_font_family = "Helvetica Neue";
#else
static constexpr std::string_view installed_font_family = "DejaVu Sans";
#endif
static constexpr std::string_view missing_font_family = "No Such Family 7Q";

static void should_answer_which_font_families_are_installed()
{
	assert_equal(true, render::font_family_installed(installed_font_family), "a family the system has");
	std::string lower(installed_font_family);
	for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	assert_equal(true, render::font_family_installed(lower), "named in any case");
	assert_equal(false, render::font_family_installed(missing_font_family), "a family it has not");
	assert_equal(false, render::font_family_installed(""), "no name at all");

	for (const auto generic : {"serif", "sans-serif", "monospace"})
	{
		const auto family = render::resolve_font_family(generic);
		assert_equal(false, family.empty(), generic, "a generic family resolves to a face");
		assert_equal(true, render::font_family_installed(family), generic, "that the system has");
		assert_equal(true, render::font_family_installed(generic), generic, "so the generic family is installed");
	}
}

static void should_resolve_a_font_family_list_to_its_first_installed_family()
{
	const auto sans = render::resolve_font_family("sans-serif");
	const auto serif = render::resolve_font_family("serif");

	assert_equal(installed_font_family,
	             render::resolve_font_family(std::format("{}, {}", missing_font_family, installed_font_family)),
	             "a family the system has not is passed over");
	assert_equal(serif,
	             render::resolve_font_family(std::format("{},serif,{}", missing_font_family, installed_font_family)),
	             "for the next in the list");
	assert_equal(installed_font_family,
	             render::resolve_font_family(std::format("'{}', \"{}\"", missing_font_family, installed_font_family)),
	             "names quoted");
	assert_equal(installed_font_family,
	             render::resolve_font_family(std::format("\"serif\", {}", installed_font_family)),
	             "a quoted generic name is a family's own name");
	assert_equal(sans, render::resolve_font_family(missing_font_family),
	             "the platform's sans-serif family after the list");
	assert_equal(sans, render::resolve_font_family(""), "or for an empty one");

	render::font_desc desc;
	desc.family = std::string(installed_font_family);
	desc.size = 21;
	desc.weight = 700;
	const auto face = render::make_font(std::format("{}, serif", missing_font_family), desc);
	render::font_desc made;
	assert_equal(true, render::detail::custom_font_description(face, made), "a list makes a font");
	assert_equal(serif, made.family, "in the family it resolves to");
	assert_equal(21, made.size, "at the size asked for");
	assert_equal(700, made.weight, "and the weight");
	assert_equal(true, face == render::make_font(serif, desc), "the face of that family");
}

static void should_reject_truncated_software_texture_buffers_and_nonfinite_colors()
{
	const auto target = render::create_memory_present_target();
	const auto ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size), target,
	                                                      render::default_font_size);
	const auto tex = ctx->create_texture();
	assert_equal(true, tex != nullptr, "software texture created");
	if (!tex) return;

	// 4x4 bgra8 needs at least 3*16 + 16 = 64 bytes; truncated buffer must fail.
	const std::vector<uint8_t> small_buf(40, 0x80);
	assert_equal(true,
	             tex->update({4, 4}, core::pixel_format::bgra8, core::orientation::top_left, small_buf.data(), 16,
	                         small_buf.size()) == render::texture_update_result::failed,
	             "truncated 8-bit buffer is rejected");

	// Stride narrower than width * bpp must fail.
	assert_equal(true,
	             tex->update({4, 4}, core::pixel_format::bgra8, core::orientation::top_left, small_buf.data(), 8,
	                         small_buf.size()) == render::texture_update_result::failed,
	             "stride narrower than row bytes is rejected");

	// Wide 4x4 rgba16 needs 4*32 = 128 bytes; truncated buffer must fail.
	const std::vector<uint8_t> small_wide(64, 0x80);
	assert_equal(true,
	             tex->update({4, 4}, core::pixel_format::rgba16, core::orientation::top_left, small_wide.data(), 32,
	                         small_wide.size()) == render::texture_update_result::failed,
	             "truncated 16-bit buffer is rejected");

	// Exact full buffer succeeds.
	const std::vector<uint8_t> full_buf(64, 0x80);
	assert_equal(true,
	             tex->update({4, 4}, core::pixel_format::bgra8, core::orientation::top_left, full_buf.data(), 16,
	                         full_buf.size()) == render::texture_update_result::tex_created,
	             "full 8-bit buffer succeeds");

	// Switching BGRA (4x4) -> NV12 (8x8) -> BGRA (4x4) must report tex_created on the size return.
	const auto nv12 = std::make_shared<core::surface>();
	assert_equal(true, nv12->alloc(8, 8, core::pixel_format::nv12) != nullptr, "nv12 allocated");
	std::memset(nv12->pixels(), 128, nv12->size());
	assert_equal(true, tex->update(core::const_surface_ptr(nv12)) == render::texture_update_result::tex_created,
	             "nv12 size change reports tex_created");
	assert_equal(true,
	             tex->update({4, 4}, core::pixel_format::bgra8, core::orientation::top_left, full_buf.data(), 16,
	                         full_buf.size()) == render::texture_update_result::tex_created,
	             "returning to old BGRA size after lazy YUV still reports tex_created");

	// Rotated quad draw of a lazy YUV texture across parallel bands must synchronize safely.
	assert_equal(true, tex->update(core::const_surface_ptr(nv12)) == render::texture_update_result::tex_created,
	             "re-upload nv12 for parallel quad test");
	{
		const core::scope_exit reset_bands([]
		{
			render::test_set_software_band_rows(0);
			render::test_set_software_threads(0);
		});
		render::test_set_software_band_rows(4);
		render::test_set_software_threads(4);
		core::quadd rotated;
		rotated[0] = {2.0, 1.0};
		rotated[1] = {15.0, 3.0};
		rotated[2] = {13.0, 15.0};
		rotated[3] = {1.0, 13.0};
		ctx->begin_draw({16, 16}, render::default_font_size, {});
		ctx->clear(core::color(0.0f, 0.0f, 0.0f, 1.0f));
		ctx->draw_texture(tex, rotated, {0, 0, 8, 8}, 1.0f, render::texture_sampler::bilinear);
		ctx->render();
	}

	// NaN and Inf colour channels clamp cleanly without undefined float-to-int conversion.
	constexpr core::sizei extent{16, 16};
	const auto nan = std::numeric_limits<float>::quiet_NaN();
	const auto inf = std::numeric_limits<float>::infinity();
	ctx->begin_draw(extent, render::default_font_size, {});
	ctx->clear(core::color(0.0f, 0.0f, 0.0f, 1.0f));
	ctx->draw_rect(core::recti(0, 0, 8, 8), core::color(nan, inf, -inf, 1.0f));
	ctx->draw_rect(core::recti(8, 0, 16, 8), core::color(1.0f, 1.0f, 1.0f, nan));
	ctx->render();
	const auto pixels = client_pixels(target, extent);
	assert_equal(0, static_cast<int>(pixels[0]), "-inf blue clamps to 0");
	assert_equal(255, static_cast<int>(pixels[1]), "+inf green clamps to 255");
	assert_equal(0, static_cast<int>(pixels[2]), "NaN red clamps to 0");
	assert_equal(0, static_cast<int>(pixels[8 * 4 + 1]), "NaN alpha draws nothing");
}

#ifdef _WIN32
void register_render_win_tests(test_registry& tests);
#endif
void register_render_primitives_tests(test_registry& tests);
void register_render_polygon_tests(test_registry& tests);
void register_render_raster_tests(test_registry& tests);

static void register_tests(test_registry& tests)
{
#ifdef _WIN32
	register_render_win_tests(tests);
#endif
	register_render_primitives_tests(tests);
	register_render_polygon_tests(tests);
	register_render_raster_tests(tests);
	tests.add("Should leave colour unchanged when neutral"s, should_leave_colour_unchanged_when_neutral);
	tests.add("Should desaturate to grey"s, should_desaturate_to_grey);
	tests.add("Should build tone curves that neither fold back nor clip"s,
	          should_build_tone_curves_that_neither_fold_back_nor_clip);
	tests.add("Should vibrance muted colours and keep every hue"s, should_vibrance_muted_colours_and_keep_every_hue);
	tests.add("Should keep saturation through a change of tone"s, should_keep_saturation_through_a_change_of_tone);
	tests.add("Should keep a neutral luma through white balance"s, should_keep_a_neutral_luma_through_white_balance);
	tests.add("Should grade sixteen bit pictures at their own precision"s,
	          should_grade_sixteen_bit_pictures_at_their_own_precision);
	tests.add("Should grade the software preview as apply saves"s, should_grade_the_software_preview_as_apply_saves);
	tests.add("Should present vertex rectangles updated after the scene"s,
	          should_present_vertex_rectangles_updated_after_the_scene);
	tests.add("Should present a frame once and only its damage"s, should_present_a_frame_once_and_only_its_damage);
	tests.add("Should keep the pixels outside the damage"s, should_keep_the_pixels_outside_the_damage);
	tests.add("Should hold a buffer across a resize drag"s, should_hold_a_buffer_across_a_resize_drag);
	tests.add("Should repaint the whole client into a fresh buffer"s,
	          should_repaint_the_whole_client_into_a_fresh_buffer);
	tests.add("Should repaint the damage over the neutral shade"s, should_repaint_the_damage_over_the_neutral_shade);
	tests.add("Should replay a frame in bands that tile its damage"s,
	          should_replay_a_frame_in_bands_that_tile_its_damage);
	tests.add("Should draw a frame in bands exactly as in one"s, should_draw_a_frame_in_bands_exactly_as_in_one);
	tests.add("Should draw text the damage missed when a redraw reaches it"s,
	          should_draw_text_the_damage_missed_when_a_redraw_reaches_it);
	tests.add("Should count what the software renderer draws"s, should_count_what_the_software_renderer_draws);
	tests.add("Should give what rendering cost as the rows of a table"s,
	          should_give_what_rendering_cost_as_the_rows_of_a_table);
	tests.add("Should leave the exit lines to an application that reports them"s,
	          should_leave_the_exit_lines_to_an_application_that_reports_them);
	tests.add("Should render styled text with its outline"s, should_render_styled_text_with_its_outline);
	tests.add("Should measure text by one set of rules"s, should_measure_text_by_one_set_of_rules);
	tests.add("Should draw text inside its box"s, should_draw_text_inside_its_box);
	tests.add("Should answer which font families are installed"s, should_answer_which_font_families_are_installed);
	tests.add("Should resolve a font family list to its first installed family"s,
	          should_resolve_a_font_family_list_to_its_first_installed_family);
	tests.add("Should reject truncated software texture buffers and non-finite colours"s,
	          should_reject_truncated_software_texture_buffers_and_nonfinite_colors);
}

int main(const int argc, char* argv[])
{
	core::set_app_name("LibDesktop-Render-Tests");
	std::setlocale(LC_CTYPE, "C.UTF-8");
	const platform::thread_init thread;
	platform::set_ui_thread();
	platform::start_log();

	struct registry final : test_registry
	{
		std::vector<std::pair<std::string, std::function<void()>>> tests;
		void add(std::string name, std::function<void()> f) override
		{
			tests.emplace_back(std::move(name), std::move(f));
		}
	} all;

	register_tests(all);
	return run_registered_tests(all, argc, argv, [] { return std::vector<std::string>{}; });
}
