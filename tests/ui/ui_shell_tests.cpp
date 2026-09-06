// libdesktop-ui's shell tests: the keys a realtime application reads, its step clock, the canvas and surface
// elements, and a capture drawn with no window.

#include "libdesktop/ui.h"
#include "libdesktop/ui/shell.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

using namespace std::literals;

namespace
{
	// A frame that records what was asked of it, as a window would be asked to paint or re-present.
	class recording_frame final : public ui::null_frame
	{
	public:
		std::vector<core::recti> invalidated;
		std::vector<core::recti> redrawn;

		void invalidate(const core::recti bounds = {}, bool = false) override { invalidated.push_back(bounds); }
		void redraw(const core::recti bounds = {}) override { redrawn.push_back(bounds); }
	};

	core::surface_ptr picture(const core::sizei extent, const uint32_t pixel)
	{
		auto result = std::make_shared<core::surface>();
		if (!result->alloc(extent, core::pixel_format::bgra8)) return {};
		for (auto y = 0; y < extent.cy; ++y)
			for (auto x = 0; x < extent.cx; ++x) result->set_pixel(x, y, pixel);
		return result;
	}

	void should_hold_keys_between_their_press_and_release()
	{
		ui::key_input keys;
		keys.down(platform::key::a);
		assert_equal(true, keys.held(platform::key::a), "a key goes down");
		assert_equal(true, keys.pressed(platform::key::a), "pressed in the step it went down in");

		keys.next_step();
		keys.down(platform::key::a);
		assert_equal(true, keys.held(platform::key::a), "still held through a repeat");
		assert_equal(false, keys.pressed(platform::key::a), "which is no new press");

		keys.up(platform::key::a);
		assert_equal(false, keys.held(platform::key::a), "let go");
		assert_equal(true, keys.released(platform::key::a), "released in the step it went up in");

		keys.next_step();
		assert_equal(false, keys.released(platform::key::a), "and not after");
	}

	// A tap shorter than a step is both pressed and released in one, so a step still sees it.
	void should_keep_a_tap_shorter_than_a_step()
	{
		ui::key_input keys;
		keys.down(platform::key::space);
		keys.up(platform::key::space);
		assert_equal(true, keys.pressed(platform::key::space), "the tap is a press");
		assert_equal(true, keys.released(platform::key::space), "and a release");
		assert_equal(false, keys.held(platform::key::space), "and nothing held");
	}

	void should_let_go_of_every_key_when_the_keyboard_goes()
	{
		ui::key_input keys;
		keys.down(platform::key::w);
		keys.down(platform::key::s);
		keys.release_all();
		assert_equal(false, keys.held(platform::key::w), "losing the keyboard lets go of every key");
		assert_equal(false, keys.held(platform::key::s), "both of them");
		assert_equal(true, keys.released(platform::key::w), "as a release");
		assert_equal(false, keys.held(static_cast<platform::key>(0x1000)), "and a code past the table is never held");
	}

	void should_step_at_a_fixed_rate()
	{
		ui::step_pacer pacer(50);
		assert_near(0.02, pacer.step_seconds(), 1e-12, "a step is a fiftieth of a second");
		assert_equal(0, pacer.due(0.015), "short of a step, nothing is due");
		assert_equal(5, static_cast<int>(pacer.wait().count()), "until the rest of it passes");
		assert_equal(1, pacer.due(0.010), "the rest of it makes one");
		assert_equal(2, pacer.due(0.040), "two steps' time makes two");
		assert_equal(1, pacer.due(0.020), "a step exactly is one, rounding aside");
		assert_equal(5, pacer.due(10.0), "a stall makes no more than five");
		assert_equal(0, pacer.due(0.0), "and what it held back is dropped");

		assert_equal(0, pacer.due(0.015), "three quarters of a step waits");
		pacer.rate(100.0);
		assert_near(0.01, pacer.step_seconds(), 1e-12, "a new rate makes a hundredth of a second a step");
		assert_equal(1, pacer.due(0.0), "and the time that waited counts towards it");
		assert_equal(1, pacer.due(0.005), "with what is left over");

		assert_equal(0, pacer.due(0.009), "nine tenths of a step waits");
		pacer.restart();
		assert_equal(0, pacer.due(0.002), "and is forgotten after a pause");

		const ui::step_pacer fractional(12.5);
		assert_near(0.08, fractional.step_seconds(), 1e-12, "a rate need not be whole");
	}

	// An audio stream with room for a number of blocks, which the test plays out by hand.
	class block_stream final : public platform::audio_stream
	{
	public:
		explicit block_stream(const int room) : _room(room) {}

		int queued_blocks() const override { return _queued; }
		bool can_write() const override { return _queued < _room; }
		void wait_for_buffer(const core::thread_event&, std::chrono::milliseconds) override {}
		bool write(const std::span<const int16_t> samples) override
		{
			if (!can_write() || samples.empty()) return false;
			++_queued;
			return true;
		}
		void set_volume(float) override {}
		void stop() override { _queued = 0; }

		void play_one() { _queued = std::max(0, _queued - 1); }

	private:
		int _room;
		int _queued = 0;
	};

	// Steps paced by a stream keep the sound card's time: one whenever it has room for a block, whatever the clock
	// says, and none while it is full.
	void should_step_as_an_audio_stream_makes_room()
	{
		const auto stream = std::make_shared<block_stream>(2);
		const std::vector<int16_t> block(441);
		ui::step_pacer pacer(100);
		pacer.pace_by(stream);

		assert_equal(1, pacer.due(0.0), "a stream with room makes a step due at once");
		stream->write(block);
		assert_equal(1, pacer.due(1.0), "one at a time, however long it has been");
		stream->write(block);
		assert_equal(0, pacer.due(1.0), "none while it is full");
		assert_equal(1, static_cast<int>(pacer.wait().count()), "so the loop asks again shortly");
		stream->play_one();
		assert_equal(1, pacer.due(0.0), "and one as soon as a block has played");

		stream->write(block);
		assert_equal(0, pacer.due(0.009), "the time a full stream waits");
		pacer.pace_by(nullptr);
		assert_equal(0, pacer.due(0.009), "is not caught up by the clock that paces again");
		assert_equal(1, pacer.due(0.001), "which steps from when it took over");
	}

	void should_fit_a_picture_by_whole_multiples()
	{
		const auto fitted = ui::fit_picture({320, 200}, {0, 0, 1000, 700}, true, 1.0);
		assert_equal(960, fitted.width(), "three times across fits");
		assert_equal(600, fitted.height(), "and three times down");
		assert_equal(20, fitted.left, "centred across");
		assert_equal(50, fitted.top, "and down");

		const auto stretched = ui::fit_picture({320, 200}, {0, 0, 1000, 700}, false, 1.0);
		assert_equal(1000, stretched.width(), "without multiples it fills the width");
		assert_equal(625, stretched.height(), "keeping its shape");

		const auto tall = ui::fit_picture({320, 200}, {0, 0, 1000, 800}, true, 1.2);
		assert_equal(960, tall.width(), "tall pixels keep a whole multiple across");
		assert_equal(800, tall.height(), "and are nearest the aspect down");
		assert_equal(true, ui::fit_picture({}, {0, 0, 10, 10}, true, 1.0).is_empty(), "no picture, no place");
	}

	void should_draw_a_canvas_clipped_to_its_bounds()
	{
		core::recti drawn;
		core::recti clip;
		const auto canvas = std::make_unique<ui::canvas_element>([&](render::draw_context& dc, const core::recti bounds)
		{
			drawn = bounds;
			clip = dc.clip_bounds();
			dc.draw_rect(bounds, core::color(1.0f, 0.0f, 0.0f, 1.0f));
		});

		ui::test::fake_draw_context dc;
		canvas->layout(dc, {10, 20, 110, 70});
		canvas->render(dc, {5, 5});
		assert_equal(true, drawn == core::recti(15, 25, 115, 75), "the callback draws where the canvas sits");
		assert_equal(true, clip == core::recti(15, 25, 115, 75), "clipped to it");
		assert_equal(true, dc.clip_bounds() == core::recti(0, 0, 1024, 768), "and the clip is restored after");
	}

	// A picture the size of the last re-presents the window's scene over itself alone; one of a new size
	// asks for the scene to be painted again.
	void should_present_a_new_picture_without_painting_again()
	{
		recording_frame frame;
		const auto element = std::make_unique<ui::surface_element>();
		ui::test::recording_draw_context dc;
		element->layout(dc, {0, 0, 200, 100});

		const auto first = picture({100, 50}, 0xff112233u);
		element->present(first, frame);
		assert_equal(1, static_cast<int>(frame.invalidated.size()), "the first picture is painted");

		element->render(dc, {});
		assert_equal(1, static_cast<int>(dc.textures.size()), "and drawn");
		assert_equal(true, dc.textures.back().bounds == core::recti(0, 0, 200, 100), "fitted to the bounds");
		assert_equal(true, dc.textures.back().texture->surface == first, "from its pixels");

		const auto second = picture({100, 50}, 0xff445566u);
		element->present(second, frame);
		assert_equal(1, static_cast<int>(frame.invalidated.size()), "the next of its size is not painted");
		assert_equal(1, static_cast<int>(frame.redrawn.size()), "but re-presented");
		assert_equal(true, frame.redrawn.back() == core::recti(0, 0, 200, 100), "over the picture alone");
		assert_equal(true, dc.textures.back().texture->surface == second, "with its pixels in the texture");

		const auto mapped = element->picture_point({150, 75});
		assert_equal(true, mapped.has_value(), "a point on the picture maps onto it");
		assert_equal(75, mapped ? mapped->x : -1, "at its own scale across");
		assert_equal(37, mapped ? mapped->y : -1, "and down");
		assert_equal(true, !element->picture_point({300, 75}).has_value(), "and one beside it does not");

		const auto lost = dc.textures.back().texture;
		element->dispatch_event({ui::element_event_type::free_graphics_resources, nullptr});
		element->render(dc, {});
		assert_equal(true, dc.textures.back().texture != lost, "a lost device's texture is made again as it paints");
		assert_equal(true, dc.textures.back().texture->surface == second, "holding the picture shown");

		element->present(picture({64, 64}, 0xff000000u), frame);
		assert_equal(2, static_cast<int>(frame.invalidated.size()), "a new size is painted again");
	}

	// A picture placed - zoomed past the bounds - is drawn where it is put, clipped to the element, and a point maps onto
	// it there; placed nowhere, it is fitted again.
	void should_draw_a_picture_where_it_is_placed()
	{
		recording_frame frame;
		const auto element = std::make_unique<ui::surface_element>();
		ui::test::recording_draw_context dc;
		element->layout(dc, {0, 0, 200, 100});
		element->present(picture({100, 50}, 0xff112233u), frame);

		element->place(core::recti{-100, -50, 300, 150});
		element->render(dc, {});
		assert_equal(true, dc.textures.back().bounds == core::recti(-100, -50, 300, 150), "drawn where it is placed");
		assert_equal(true, element->picture_bounds() == core::recti(-100, -50, 300, 150), "which is where it is");
		const auto mapped = element->picture_point({100, 50});
		assert_equal(true, mapped && mapped->x == 50 && mapped->y == 25, "the middle of the bounds its middle");

		element->place(std::nullopt);
		element->render(dc, {});
		assert_equal(true, dc.textures.back().bounds == core::recti(0, 0, 200, 100), "and fitted once placed nowhere");
	}

	// Pixels another holds - an emulator's frame - are copied into a surface the element keeps, written over in place
	// for the next frame while nothing else holds it, and a view it cannot copy presents nothing new.
	void should_present_pixels_another_holds()
	{
		recording_frame frame;
		const auto element = std::make_unique<ui::surface_element>();
		ui::test::recording_draw_context dc;
		element->layout(dc, {0, 0, 200, 100});

		std::vector<uint32_t> screen(4 * 2, 0x00112233);
		assert_equal(true, element->present(core::packed_view(screen.data(), 4, 2), frame), "a frame is presented");
		const auto* const first = element->picture().get();
		assert_equal(true, first && first->dimensions() == core::sizei{4, 2}, "copied at its size");
		assert_equal(0x00112233u, first ? first->get_pixel(3, 1) : 0u, "with its pixels");

		screen[0] = 0x00445566;
		assert_equal(true, element->present(core::packed_view(screen.data(), 4, 2), frame), "and the next");
		assert_equal(true, element->picture().get() == first, "into the same surface, which nothing else held");
		assert_equal(0x00445566u, element->picture()->get_pixel(0, 0), "written over in place");

		const auto kept = element->picture();
		screen[0] = 0x00778899;
		assert_equal(true, element->present(core::packed_view(screen.data(), 4, 2), frame), "a frame after one kept");
		assert_equal(true, element->picture() != kept && kept->get_pixel(0, 0) == 0x00445566u,
		             "goes into another surface, leaving the one held as it was");

		const auto shown = element->picture();
		assert_equal(false, element->present(core::surface_view{}, frame), "a view of nothing is refused");
		assert_equal(true, element->picture() == shown, "leaving the picture shown");
	}

	void should_capture_an_element_with_no_window()
	{
		const auto canvas = std::make_unique<ui::canvas_element>([](render::draw_context& dc, const core::recti bounds)
		{
			const std::array<core::pointd, 3> triangle{{{bounds.left + 4.0, bounds.top + 4.0},
			                                            {bounds.right - 4.0, bounds.top + 4.0},
			                                            {bounds.left + 4.0, bounds.bottom - 4.0}}};
			dc.draw_polygon(triangle, {.fill = core::color(0.0f, 1.0f, 0.0f, 1.0f), .smooth = false});
		});

		const auto surface = ui::render_to_surface(*canvas, {64, 48}, core::color(0.0f, 0.0f, 0.0f, 1.0f));
		assert_equal(true, surface != nullptr, "a capture is drawn");
		if (!surface) return;
		assert_equal(true, surface->dimensions() == core::sizei{64, 48}, "at the size asked for");
		assert_equal(0xff00ff00u, surface->get_pixel(10, 10), "with what the element draws");
		assert_equal(0xff000000u, surface->get_pixel(58, 42), "on its background");
	}

	// A shell given a recording frame in place of a window, which no test can make.
	class pointer_shell final : public ui::shell
	{
	public:
		pointer_shell() : shell(ui::shell_options{}) {}

		ui::element_ptr make_content() override { return {}; }
		ui::frame& frame() const override { return recorder; }
		bool hovered() const { return _hover; }

		bool key(const platform::key key, platform::key_state) override
		{
			heard.push_back(key);
			return true;
		}

		mutable recording_frame recorder;
		std::vector<platform::key> heard;
	};

	// A key pressed while the steps stood paused is held, not newly pressed, once they go on.
	void should_hold_a_key_pressed_while_paused()
	{
		pointer_shell shell;
		shell.pause(true);
		assert_equal(true, shell.paused(), "the steps stand paused");
		shell.keys().down(platform::key::a);
		shell.pause(false);
		assert_equal(false, shell.paused(), "and go on");
		assert_equal(true, shell.keys().held(platform::key::a) && !shell.keys().pressed(platform::key::a),
		             "with the key held, not pressed");
	}

	// Keys reach the application's key through the shell's own key_down, which no application can replace, after its
	// menus' chords and accelerators; and losing the keyboard ends a chord begun.
	void should_give_the_application_the_keys_its_menus_leave()
	{
		pointer_shell shell;
		assert_equal(true, shell.key_down(platform::key::a, {}), "a key the menus leave is the application's");
		assert_equal(true, static_cast<ui::frame_host&>(shell).send_event(ui::key_event{platform::key::b, {}}),
		             "however the frame asks");
		assert_equal(true, shell.heard == std::vector<platform::key>{platform::key::a, platform::key::b},
		             "each heard by its key");

		std::vector<std::string> waits;
		shell.commands().chords().waiting = [&waits](const std::string_view first)
		{
			waits.emplace_back(first);
		};
		const auto folder = std::make_shared<ui::command>();
		folder->chord = {platform::key::k, platform::keyboard_accelerator_t::control};
		folder->accelerators.push_back({platform::key::o, platform::keyboard_accelerator_t::control});
		shell.commands().add(folder);
		platform::key_state control;
		control.control = true;
		assert_equal(true, shell.key_down(platform::key::k, control), "a chord begun");
		assert_equal(true, shell.heard.size() == 2u, "which the application does not hear");
		shell.send_event(ui::activate_event{false});
		assert_equal(true, !shell.commands().chords().pending() && waits.size() == 2 && waits.back().empty(),
		             "ends when the window loses the keyboard");
	}

	void should_not_paint_again_for_a_pointer_over_nothing()
	{
		pointer_shell shell;
		ui::test::fake_measure_context mc;
		shell.on_window_layout(mc, {320, 200}, false);

		shell.send_event(ui::pointer_move_event{{.loc = {40, 50}, .captured = false}});
		shell.send_event(ui::pointer_move_event{{.loc = {41, 52}, .captured = false}});
		assert_equal(0, static_cast<int>(shell.recorder.invalidated.size()),
		             "moving over content with nothing to answer the pointer paints nothing again");
		assert_equal(true, shell.hovered(), "though the pointer is over the window");

		shell.send_event(ui::pointer_move_event{{.loc = {400, 50}, .captured = false}});
		assert_equal(false, shell.hovered(), "and is not once it leaves the laid out window");

		shell.send_event(ui::pointer_move_event{{.loc = {40, 50}, .captured = false}});
		shell.send_event(ui::pointer_leave_event{{.loc = {40, 50}}});
		assert_equal(0, static_cast<int>(shell.recorder.invalidated.size()), "nor does it leaving the window");
		assert_equal(false, shell.hovered(), "which it is then not over");
	}
}

void register_ui_shell_tests(test_registry& tests)
{
	tests.add("Should hold keys between their press and release"s, should_hold_keys_between_their_press_and_release);
	tests.add("Should keep a tap shorter than a step"s, should_keep_a_tap_shorter_than_a_step);
	tests.add("Should let go of every key when the keyboard goes"s, should_let_go_of_every_key_when_the_keyboard_goes);
	tests.add("Should step at a fixed rate"s, should_step_at_a_fixed_rate);
	tests.add("Should step as an audio stream makes room"s, should_step_as_an_audio_stream_makes_room);
	tests.add("Should hold a key pressed while paused"s, should_hold_a_key_pressed_while_paused);
	tests.add("Should fit a picture by whole multiples"s, should_fit_a_picture_by_whole_multiples);
	tests.add("Should draw a canvas clipped to its bounds"s, should_draw_a_canvas_clipped_to_its_bounds);
	tests.add("Should present a new picture without painting again"s,
	          should_present_a_new_picture_without_painting_again);
	tests.add("Should present pixels another holds"s, should_present_pixels_another_holds);
	tests.add("Should draw a picture where it is placed"s, should_draw_a_picture_where_it_is_placed);
	tests.add("Should capture an element with no window"s, should_capture_an_element_with_no_window);
	tests.add("Should not paint again for a pointer over nothing"s, should_not_paint_again_for_a_pointer_over_nothing);
	tests.add("Should give the application the keys its menus leave"s,
	          should_give_the_application_the_keys_its_menus_leave);
}
