// libdesktop-ui's bubble drawing test, which paints a headless bubble popup into a CPU surface.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/bubble.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <set>

using namespace std::literals;

namespace
{
	// Where the bubble placed its popup, kept by the test, which outlives the popup the bubble owns.
	struct popup_record
	{
		ui::frame_id id = 0;
		core::recti bounds;
		bool visible = false;

		// Paints what draws in the popup, as its window would, while the popup is there.
		void paint(render::draw_context& dc) const
		{
			auto* const frame = ui::find_frame(id);
			if (auto* const content = frame ? frame->listener() : nullptr) content->on_window_paint(dc);
		}
	};

	// The popup a bubble owns, writing where it is placed into the test's record.
	class bubble_capture_frame final : public ui::null_frame
	{
	public:
		bubble_capture_frame(popup_record& record, ui::frame_host& content) : _record(record), _content(content)
		{
			_record.id = id();
		}

		ui::frame_host* listener() const override { return &_content; }
		core::recti window_bounds() const override { return _record.bounds; }
		void window_bounds(const core::recti value, const bool show) override
		{
			_record.bounds = value;
			_record.visible = show;
		}
		bool is_visible() const override { return _record.visible; }
		void show(const bool value) override { _record.visible = value; }

	private:
		popup_record& _record;
		ui::frame_host& _content;
	};

	// Captures the popup a drawn bubble creates without needing a real window frame.
	struct bubble_capture_host
	{
		ui::test::fake_measure_context measure;
		core::recti work{0, 0, 1000, 800};
		// Kept with the host, which outlives the bubble and so the popups it owns.
		std::vector<std::unique_ptr<popup_record>> popups;

		ui::bubble_ops ops()
		{
			return {
				.create_popup = [this](ui::frame_host& content) -> ui::frame_ptr
			{
				popups.push_back(std::make_unique<popup_record>());
				return std::make_unique<bubble_capture_frame>(*popups.back(), content);
			},
				.measure = [this](ui::frame&) -> render::measure_context* { return &measure; },
				.work_area = [this](core::recti) -> core::recti { return work; },
			};
		}
	};

	// A bubble draws its own picture, the same on every backend: its body in the bubble's colour, an arrow out of the
	// side facing what it points at and no other, and a soft shadow round it that is gone by the popup's corners.
	void should_draw_a_bubble_with_its_arrow_and_shadow()
	{
		ui::style::install({});

		enum class edge
		{
			top,
			right,
			bottom,
			left
		};

		struct side
		{
			std::string_view name;
			core::recti anchor;
			bool horizontal;
			edge facing;
		};
		const side sides[] = {
			{"top", {300, 20, 340, 40}, false, edge::top},
			{"bottom", {300, 300, 340, 320}, false, edge::bottom},
			{"left", {20, 300, 60, 320}, true, edge::left},
			{"right", {300, 300, 340, 320}, true, edge::right},
		};

		for (const auto& s : sides)
		{
			const auto placement = ui::place_bubble({}, s.anchor, -1, s.horizontal, {0, 0, 1000, 800});
			bubble_capture_host host;
			const auto bubble = ui::create_drawn_bubble(host.ops());
			bubble->show(std::make_unique<ui::element>(), s.anchor, -1, 300, s.horizontal);
			assert_equal(true, host.popups.size() == 1, std::format("{} bubble popup", s.name));
			if (host.popups.empty()) continue;
			const auto& popup = *host.popups.back();
			assert_equal(true, popup.bounds == placement.bounds, std::format("{} bubble placement", s.name));

			const auto surface = std::make_shared<core::surface>();
			const auto context = render::create_surface_context(surface);
			assert_equal(true, context != nullptr, std::format("{} context", s.name));
			if (!context) continue;

			const auto extent = placement.bounds.extent();
			context->begin_draw(extent, render::default_font_size, {});
			context->colors.background = ui::style::colors.bubble_background;
			popup.paint(*context);
			assert_equal(false, context->render().failed, std::format("{} bubble render", s.name));
			if (surface->dimensions() != extent) continue;

			const auto body = surface->get_pixel(extent.cx / 2, extent.cy / 2);
			assert_equal(0xffu, body >> 24, std::format("{} body is opaque", s.name));

			// The middle of the margin round the body on each side: the arrow is the only body there.
			const auto arrow_in = [&](const edge e)
			{
				const auto horizontal_edge = e == edge::top || e == edge::bottom;
				const auto across = e == edge::top || e == edge::left ? 8
				                                                      : (horizontal_edge ? extent.cy : extent.cx) - 9;
				auto found = 0;
				for (auto along = 0; along < (horizontal_edge ? extent.cx : extent.cy); ++along)
				{
					const auto x = horizontal_edge ? along : across;
					const auto y = horizontal_edge ? across : along;
					if (surface->get_pixel(x, y) == body) ++found;
				}
				return found;
			};

			for (const auto e : {edge::top, edge::right, edge::bottom, edge::left})
			{
				assert_equal(e == s.facing, arrow_in(e) > 0,
				             std::format("{} bubble's arrow only where it points", s.name));
			}

			// Opposite the arrow there is only the shadow, a little way in from the popup's edge.
			const auto opposite = static_cast<edge>((static_cast<int>(s.facing) + 2) % 4);
			const auto x = opposite == edge::left ? 12 : opposite == edge::right ? extent.cx - 13 : extent.cx / 2;
			const auto y = opposite == edge::top ? 12 : opposite == edge::bottom ? extent.cy - 13 : extent.cy / 2;
			const auto shade = surface->get_pixel(x, y);
			assert_equal(true, shade >> 24 > 0 && shade >> 24 < 0xffu && (shade & 0xffffffu) == 0,
			             std::format("{} bubble's shadow is translucent black", s.name));
			assert_equal(0u, surface->get_pixel(0, 0) >> 24,
			             std::format("{} bubble's shadow is gone by its corners", s.name));
		}
	}

	// Every list, grid and strip draws its entries' states alike: a selection is full while its pane has the
	// keyboard and muted while it has not, and never the colour of a hover; the keyboard's ring goes round what it is
	// on, or inside it where asked; and a row's tone is the palette's own colour, normal leaving text as it was.
	void should_draw_entry_states_alike()
	{
		ui::style::install({});

		const auto active = ui::selection_fill(true);
		const auto muted = ui::selection_fill(false);
		assert_equal(true, active != muted, "a selection is muted while its pane has not the keyboard");
		assert_equal(true, active != ui::selection_fill(true, true), "and lightened under the pointer");
		assert_equal(true, muted != ui::hover_fill() && active != ui::hover_fill(), "and never reads as a hover");
		assert_equal(true, ui::marquee_fill(1.0f).a == 0.5f, "the marquee band is half see-through");

		assert_equal(0u, ui::style::tone_text(ui::style::tone::normal), "a normal row keeps its text colour");
		const std::set<core::color32> tones{ui::style::tone_text(ui::style::tone::muted),
		                                    ui::style::tone_text(ui::style::tone::accent),
		                                    ui::style::tone_text(ui::style::tone::caution),
		                                    ui::style::tone_text(ui::style::tone::succeeded),
		                                    ui::style::tone_text(ui::style::tone::failed)};
		assert_equal(5u, static_cast<unsigned>(tones.size()), "and every other tone reads apart from the rest");

		// On a light palette, muted text lightens toward the background and semantic tones darken for contrast.
		auto light = ui::style::colors;
		light.view_background = 0x00f5f5f5;
		light.view_text = 0x00222222;
		ui::style::set_palette(light);
		const auto light_muted = ui::style::tone_text(ui::style::tone::muted);
		const auto light_failed = ui::style::tone_text(ui::style::tone::failed);
		assert_equal(true, core::get_r(light_muted) > core::get_r(light.view_text),
		             "muted text on a light palette lightens rather than darkens");
		assert_equal(true, core::get_r(light_failed) < core::get_r(light.warning_background),
		             "semantic tones darken on a light palette");
		ui::style::install({});

		const auto surface = std::make_shared<core::surface>();
		const auto context = render::create_surface_context(surface);
		assert_equal(true, context != nullptr, "a context to draw the ring in");
		if (!context) return;

		context->begin_draw({40, 40}, render::default_font_size, {});
		const core::recti part{10, 10, 30, 30};
		ui::draw_keyboard_ring(*context, part);
		ui::draw_keyboard_ring(*context, part, true);
		assert_equal(false, context->render().failed, "the rings render");
		if (surface->dimensions() != core::sizei{40, 40}) return;

		assert_equal(0xffu, surface->get_pixel(9, 20) >> 24, "the ring goes round the part");
		assert_equal(0xffu, surface->get_pixel(10, 20) >> 24, "or inside it");
		assert_equal(0u, surface->get_pixel(20, 20) >> 24, "and leaves the part itself alone");

		ui::test::fake_draw_context empty({0, 0, 200, 100});
		ui::draw_empty_message(empty, {0, 0, 200, 100}, "Nothing here");
		assert_equal(true, empty.drawn_text().contains("Nothing here"), "an area with nothing to show says so");
	}

	// An icon marked mirrored is its glyph turned round left to right, at the size and colour the glyph draws at.
	void should_draw_a_mirrored_icon_turned_round()
	{
		const auto glyph = static_cast<icon_index>(U'L');
		assert_equal(true, ui::is_mirrored(ui::mirrored(glyph)) && !ui::is_mirrored(glyph), "the mark is the icon's");
		assert_equal(true, ui::icon_to_utf8(ui::mirrored(glyph)) == "L", "its text the glyph's");

		const core::sizei extent{24, 24};
		const auto draw = [extent](const icon_index icon)
		{
			auto surface = std::make_shared<core::surface>();
			const auto context = render::create_surface_context(surface);
			if (!context) return core::surface_ptr{};
			context->begin_draw(extent, render::default_font_size, {});
			context->clear(core::color(0.0f, 0.0f, 0.0f, 0.0f));
			ui::draw_icon(*context, icon, core::recti(extent), core::color(1.0f, 1.0f, 1.0f, 1.0f), {},
			              render::font_face::dialog);
			return context->render().failed || surface->dimensions() != extent ? core::surface_ptr{} : surface;
		};

		const auto plain = draw(glyph);
		const auto turned = draw(ui::mirrored(glyph));
		assert_equal(true, plain && turned, "both draw");
		if (!plain || !turned) return;

		auto inked = 0;
		auto differ = 0;
		for (auto y = 0; y < extent.cy; ++y)
			for (auto x = 0; x < extent.cx; ++x)
			{
				const auto a = static_cast<int>(plain->get_pixel(x, y) >> 24);
				const auto b = static_cast<int>(turned->get_pixel(extent.cx - 1 - x, y) >> 24);
				if (a > 128) ++inked;
				if (std::abs(a - b) > 16) ++differ;
			}

		assert_equal(true, inked > 8, "the glyph is drawn");
		assert_equal(0, differ, "and the mirrored one is it turned round");
	}
}

void register_ui_render_primitives_tests(test_registry& tests)
{
	tests.add("Should draw a bubble with its arrow and shadow"s, should_draw_a_bubble_with_its_arrow_and_shadow);
	tests.add("Should draw entry states alike"s, should_draw_entry_states_alike);
	tests.add("Should draw a mirrored icon turned round"s, should_draw_a_mirrored_icon_turned_round);
}
