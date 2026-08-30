// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The SDL backend's file and picture clipboard: the paths a clipboard lists and their text, and files and
// pictures put on SDL's clipboard and read back, copied or cut, then pasted by copying or moving. What the formats of
// each system's file managers hold is tested with that system's backend.

#include "clipboard_internal.h"
#include "clipboard_support.h"
#include "system.h"
#include "test.h"
#include "video_session.h"

#include <thread>

using namespace std::literals;
using namespace platform::sdl_detail;
using namespace clipboard_support;

namespace
{
	void should_spell_a_native_path_as_core_reads_it()
	{
		assert_equal_strict("/tmp/a b/c.txt", file_path_from_native("/tmp/a b/c.txt")->pack(), "a file");
		assert_equal_strict("/tmp/dir", file_path_from_native("/tmp/dir/")->pack(), "a folder, without its separator");
		assert_equal_strict("/", file_path_from_native("/")->pack(), "the root");
		assert_equal(false, file_path_from_native("tmp/a.txt").has_value(), "a relative path");
		assert_equal(false, file_path_from_native("").has_value(), "no path");
		assert_equal(false, file_path_from_native("/tmp/a\\b").has_value(),
		             "a backslash, which core takes for a separator");
		assert_equal(false, file_path_from_native("/tmp//a").has_value(),
		             "a doubled separator, which core would not keep");
		assert_equal(false, file_path_from_native("/tmp/a\0b"sv).has_value(), "a NUL");
	}

	void should_write_the_paths_as_text()
	{
		assert_equal_strict("/a b\n/c", build_path_text(std::vector<std::string>{"/a b", "/c"}), "a line to a path");
		assert_equal_strict("", build_path_text({}), "no paths");
	}

	void should_list_folders_before_files_as_the_windows_clipboard_does()
	{
		const auto listed = clipboard_paths({core::file_path("/tmp/a.txt"), core::file_path("/tmp/b.txt")},
		                                    {core::folder_path("/tmp/one"), core::folder_path("/tmp/two")});
		assert_equal_strict("/tmp/one|/tmp/two|/tmp/a.txt|/tmp/b.txt", joined(listed), "folders, then files");

		assert_equal_strict("/tmp/a.txt",
		                    joined(clipboard_paths({core::file_path("relative/b.txt"), core::file_path("/tmp/a.txt")},
		                                           {})),
		                    "a path that is not absolute has no file: URI, and is left out");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// What SDL's clipboard holds
	///////////////////////////////////////////////////////////////////////////////////////////////

	using picture_t = std::array<uint8_t, 16>;

	// A 2 x 2 picture with each kind of alpha, in the order a clipboard_image writes pixels: the rows from the top,
	// each pixel blue, green, red and alpha.
	constexpr picture_t picture_pixels{0, 0, 255, 255, 0, 255, 0, 128, 255, 0, 0, 0, 10, 20, 30, 255};
	// The same without alpha, which a BMP need not keep.
	constexpr picture_t opaque_pixels{0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 10, 20, 30, 255};

	class test_image final : public platform::clipboard_image
	{
	public:
		core::sizei dimensions() const override { return {2, 2}; }
		void write_pixels(const std::span<uint8_t> pixels) const override
		{
			std::ranges::copy(picture_pixels, pixels.begin());
		}
	};

	// The picture as an image file.
	std::string encode_picture(const picture_t& pixels, const bool as_png)
	{
		auto copy = pixels;
		auto* const surface = SDL_CreateSurfaceFrom(2, 2, SDL_PIXELFORMAT_BGRA32, copy.data(), 8);
		auto* const stream = SDL_IOFromDynamicMem();
		std::string result;

		if (surface && stream &&
		    (as_png ? SDL_SavePNG_IO(surface, stream, false) : SDL_SaveBMP_IO(surface, stream, false)))
		{
			const auto* const bytes = static_cast<const char*>(
				SDL_GetPointerProperty(SDL_GetIOProperties(stream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));
			result.assign(bytes, static_cast<size_t>(SDL_GetIOSize(stream)));
		}

		if (stream) SDL_CloseIO(stream);
		if (surface) SDL_DestroySurface(surface);
		return result;
	}

	// A picture that offers a PNG of its own, which is what must reach the clipboard as it is.
	class png_image final : public platform::clipboard_image
	{
	public:
		explicit png_image(std::string png) : _png(std::move(png)) {}

		core::sizei dimensions() const override { return {2, 2}; }
		void write_pixels(std::span<uint8_t>) const override { ++pixel_requests; }
		bool offers_png() const override { return true; }
		std::vector<uint8_t> png() const override { return std::vector<uint8_t>(_png.begin(), _png.end()); }

		mutable int pixel_requests = 0;

	private:
		std::string _png;
	};

	// A picture that cannot give its pixels, as one that has gone cannot.
	class failing_image final : public platform::clipboard_image
	{
	public:
		core::sizei dimensions() const override { return {2, 2}; }
		void write_pixels(std::span<uint8_t>) const override { throw std::runtime_error("the picture is gone"); }
	};

	// The pixels of an image file, as rows of blue, green, red and alpha, or nothing where SDL does not read it.
	std::string pixels_of(const std::string& file, const bool is_png)
	{
		auto* const stream = SDL_IOFromConstMem(file.data(), file.size());
		auto* const loaded = stream ? (is_png ? SDL_LoadPNG_IO(stream, true) : SDL_LoadBMP_IO(stream, true)) : nullptr;
		if (!loaded) return {};

		auto* const converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_BGRA32);
		SDL_DestroySurface(loaded);
		if (!converted) return {};

		std::string result;

		for (auto y = 0; y < converted->h; ++y)
		{
			const auto* const row = static_cast<const char*>(converted->pixels) +
			                        static_cast<size_t>(y) * static_cast<size_t>(converted->pitch);
			result.append(row, static_cast<size_t>(converted->w) * 4);
		}

		SDL_DestroySurface(converted);
		return result;
	}

	std::string bytes_of(const picture_t& pixels)
	{
		return {reinterpret_cast<const char*>(pixels.data()), pixels.size()};
	}

	// A surface's pixels as bytes, the rows from the top; empty for none.
	std::string surface_bytes(const core::surface_ptr& surface)
	{
		std::string bytes;
		if (!surface) return bytes;
		const auto extent = surface->dimensions();
		for (int y = 0; y < extent.cy; ++y)
			bytes.append(reinterpret_cast<const char*>(surface->pixels_line(y)), static_cast<size_t>(extent.cx) * 4);
		return bytes;
	}

	void should_answer_nothing_without_a_display()
	{
		assert_equal(false, (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0, "no video session is open");

		const auto placed = make_file("no-display", "a.txt", "x");
		assert_equal(false, platform::set_clipboard({placed.file}, {}, nullptr, false),
		             "files are not put on a clipboard there is none of");

		const auto data = platform::clipboard();
		assert_equal(true, data != nullptr, "an object to ask, as Windows gives where it cannot open the clipboard");
		assert_equal(false, data->has_drop_files(), "it has no files");
		assert_equal(false, data->has_bitmap(), "no picture");
		assert_equal(true, data->capture_bitmap() == nullptr, "none to capture");
		assert_equal(0, data->files_description().count, "nothing counted");
		assert_equal(false, data->drop_files(placed.folder, platform::drop_effect::none).success(),
		             "and nothing to paste");
	}

	void should_put_files_on_the_clipboard_for_the_file_managers_to_paste()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());
		video.say_what_it_cannot_check();

		const auto folder = temps.next_folder("copy");
		const auto first = folder.combine_file("a file.txt");
		const auto second = folder.combine_file("caf\xC3\xA9 #1 100%.txt");
		const auto sub = folder.combine("sub folder");
		write_test_file(first, "one");
		write_test_file(second, "two");
		platform::create_folder(sub);

		assert_equal(true, platform::set_clipboard({first, second}, {sub}, nullptr, false),
		             "files are put on the clipboard", video.describe());

		const std::vector<std::string> listed{std::string(sub.text()), first.str(), second.str()};
		const auto as_text = build_path_text(listed);

		std::vector<std::string> offered(platform::sys::file_formats().begin(), platform::sys::file_formats().end());
		offered.insert(offered.end(),
		               {std::string(mime_text_utf8), std::string(mime_text), std::string(mime_utf8_string)});
		assert_equal_strict(joined(offered), joined(offered_types()),
		                    "what is offered: the formats of the desktop's file managers, then the text",
		                    video.describe());

		for (const auto type : {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING"})
		{
			assert_equal_strict(as_text, format_of(type), "the paths as text", type);
		}

		assert_equal_strict(as_text, clipboard_text_now(), "the text SDL reads");
		assert_equal_strict("<none>", format_of("image/png"), "no picture");

		const auto data = platform::clipboard();
		assert_equal(true, data != nullptr, "an object to ask");
		assert_equal(true, data->has_drop_files(), "files are on the clipboard");
		assert_equal(false, data->has_bitmap(), "and no picture");
		assert_equal_strict(joined(listed), paths_of(*data), "folders, then files, as they were put");

		const auto description = data->files_description();
		assert_equal(3, description.count, "the count");
		assert_equal_strict(listed.front(), description.first_name, "the first name is a whole path");
		assert_equal(true, description.preferred_drop_effect == platform::drop_effect::copy, "a copy");
		assert_equal(false, description.has_readonly, "none of it read-only");
		assert_equal_strict(listed.front(), data->first_path().str(), "the first path");
	}

	void should_read_a_cut_back_as_one()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("cut-mark", "cut me.txt", "x");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, true), "a cut is put on the clipboard",
		             video.describe());

		assert_equal_strict(placed.file.str(), format_of("text/plain"), "the text is the path alone");

		const auto data = platform::clipboard();
		assert_equal(true, is_cut(*data), "a paste prefers to move what was cut");
		assert_equal_strict(placed.file.str(), paths_of(*data), "the file");
	}

	void should_put_nothing_on_the_clipboard_for_an_empty_request()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		assert_equal(true, SDL_SetClipboardText("keep me"), "text is on the clipboard");
		assert_equal(false, platform::set_clipboard({}, {}, nullptr, false), "nothing to put is not put");
		assert_equal_strict("keep me", clipboard_text_now(), "and what was there is left");
	}

	void should_not_reach_the_clipboard_from_another_thread()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("thread", "a.txt", "x");
		auto set_from_worker = true;
		auto offered_to_worker = true;

		std::thread worker([&]
		{
			set_from_worker = platform::set_clipboard({placed.file}, {}, nullptr, false);
			offered_to_worker = platform::clipboard()->has_drop_files();
		});
		worker.join();

		assert_equal(false, set_from_worker, "a worker does not set the clipboard");
		assert_equal(false, offered_to_worker, "nor read it");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, false), "the UI thread does");
		assert_equal(true, platform::clipboard()->has_drop_files(), "and reads what it set");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// Pasting what is there
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_move_what_was_cut_and_empty_the_clipboard_it_was_pasted_from()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("cut-source", "moved.txt", "payload");
		const auto target = temps.next_folder("cut-target");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, true), "a cut is put on the clipboard",
		             video.describe());

		const auto data = platform::clipboard();
		const auto result = data->drop_files(target, platform::drop_effect::none);
		assert_equal(true, result.success(), "the paste", result.error_message);

		const auto landed = target.combine_file("moved.txt");
		assert_equal(1, static_cast<int>(result.created_files.files.size()), "one file made");
		assert_equal_strict(landed.str(), result.created_files.files.front().str(), "where it is");
		assert_equal(false, platform::exists(placed.file), "it has gone from where it was cut");
		assert_equal_strict("payload", read_test_file(landed), "and is where it was pasted");
		assert_equal(false, platform::clipboard()->has_drop_files(), "the clipboard no longer offers what was moved");
		assert_equal_strict("", joined(offered_types()), "nothing is on offer");
	}

	void should_copy_what_was_copied_and_name_what_it_collides_with()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto source = temps.next_folder("copy-source");
		const auto file = source.combine_file("copy.txt");
		const auto tree = source.combine("tree");
		write_test_file(file, "payload");
		platform::create_folder(tree);
		write_test_file(tree.combine_file("inner.txt"), "inner");

		const auto target = temps.next_folder("copy-target");
		write_test_file(target.combine_file("copy.txt"), "old");

		assert_equal(true, platform::set_clipboard({file}, {tree}, nullptr, false), "a copy is put on the clipboard",
		             video.describe());
		const auto data = platform::clipboard();

		auto result = data->drop_files(target, platform::drop_effect::none);
		assert_equal(true, result.success(), "the paste", result.error_message);
		assert_equal(2, static_cast<int>(result.created_files.files.size()),
		             "each made, as a file, in the order listed");
		assert_equal(0, static_cast<int>(result.created_files.folders.size()), "none as a folder");
		assert_equal_strict(std::string(target.combine("tree").text()), result.created_files.files[0].str(),
		                    "the folder, which was listed first");
		assert_equal_strict(target.combine_file("copy (2).txt").str(), result.created_files.files[1].str(),
		                    "the file, under a name that is free");
		assert_equal_strict("old", read_test_file(target.combine_file("copy.txt")), "what was there is kept");
		assert_equal_strict("payload", read_test_file(target.combine_file("copy (2).txt")), "the copy");
		assert_equal_strict("inner", read_test_file(target.combine("tree").combine_file("inner.txt")),
		                    "the folder with what it holds");
		assert_equal(true, platform::exists(file), "the original stays");
		assert_equal(true, platform::clipboard()->has_drop_files(), "and the clipboard still has it");

		result = data->drop_files(target, platform::drop_effect::none);
		assert_equal(true, result.success(), "a second paste", result.error_message);
		assert_equal_strict(std::string(target.combine("tree (2)").text()), result.created_files.files[0].str(),
		                    "a second folder");
		assert_equal_strict(target.combine_file("copy (3).txt").str(), result.created_files.files[1].str(),
		                    "and the next free name");

		const auto other = temps.next_folder("copy-other");
		result = platform::clipboard()->drop_files(other, platform::drop_effect::move);
		assert_equal(true, result.success(), "a move asked for of what was copied", result.error_message);
		assert_equal(false, platform::exists(file), "moves it");
		assert_equal(false, platform::clipboard()->has_drop_files(), "and empties the clipboard of it");
	}

	void should_copy_a_cut_when_asked_to_copy_or_link()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("cut-copy", "x.txt", "payload");
		const auto target = temps.next_folder("cut-copy-target");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, true), "a cut is put on the clipboard",
		             video.describe());
		const auto data = platform::clipboard();

		auto result = data->drop_files(target, platform::drop_effect::copy);
		assert_equal(true, result.success(), "a copy of a cut", result.error_message);
		assert_equal(true, platform::exists(placed.file), "leaves the file");
		assert_equal(true, is_cut(*platform::clipboard()), "and the cut is still there");

		result = data->drop_files(target, platform::drop_effect::link);
		assert_equal(true, result.success(), "a link", result.error_message);
		assert_equal_strict("payload", read_test_file(target.combine_file("x (2).txt")), "is a copy");
		assert_equal(true, platform::exists(placed.file), "and leaves the file");
	}

	void should_leave_a_file_cut_and_pasted_into_its_own_folder_where_it_is()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("same-folder", "x.txt", "payload");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, true), "a cut is put on the clipboard",
		             video.describe());

		const auto result = platform::clipboard()->drop_files(placed.folder, platform::drop_effect::none);
		assert_equal(true, result.success(), "the paste", result.error_message);
		assert_equal(1, static_cast<int>(result.created_files.files.size()), "answered");
		assert_equal_strict(placed.file.str(), result.created_files.files.front().str(), "as the file itself");
		assert_equal_strict("payload", read_test_file(placed.file), "which is where it was");
		assert_equal(false, platform::exists(placed.folder.combine_file("x (2).txt")), "no twin is made of a move");
		assert_equal(true, is_cut(*platform::clipboard()), "and it is still cut, to be pasted where it is wanted");

		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, false),
		             "a copy is put on the clipboard");
		const auto twin = platform::clipboard()->drop_files(placed.folder, platform::drop_effect::none);
		assert_equal(true, twin.success(), "a copy pasted there", twin.error_message);
		assert_equal_strict("payload", read_test_file(placed.folder.combine_file("x (2).txt")), "is a twin");
	}

	void should_not_empty_a_clipboard_another_program_has_filled_since()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("not-ours", "x.txt", "payload");
		const auto target = temps.next_folder("not-ours-target");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, true), "a cut is put on the clipboard",
		             video.describe());
		const auto data = platform::clipboard();

		assert_equal(true, SDL_SetClipboardText("someone else's text"), "another owner takes the clipboard");
		const auto result = data->drop_files(target, platform::drop_effect::none);
		assert_equal(true, result.success(), "the paste", result.error_message);
		assert_equal(false, platform::exists(placed.file), "moves the file");
		assert_equal_strict("someone else's text", clipboard_text_now(), "and leaves what is on the clipboard now");
	}

	void should_say_why_a_paste_fails_and_keep_what_it_made()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("fails", "here.txt", "payload");
		const auto missing = placed.folder.combine_file("gone.txt");
		const auto target = temps.next_folder("fails-target");
		assert_equal(true, platform::set_clipboard({placed.file, missing}, {}, nullptr, true),
		             "a cut of a file that is there and one that is not", video.describe());

		const auto result = platform::clipboard()->drop_files(target, platform::drop_effect::none);
		assert_equal(false, result.success(), "the paste fails");
		assert_equal(false, result.error_message.empty(), "and says why");
		assert_equal(true, platform::exists(target.combine_file("here.txt")), "after making what it could");
		assert_equal(1, static_cast<int>(result.created_files.files.size()), "and naming it");
		assert_equal(true, platform::clipboard()->has_drop_files(), "the clipboard is not emptied");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// Pictures
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_put_a_picture_on_the_clipboard_as_a_png_and_paste_it_as_one()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto folder = temps.next_folder("picture");
		assert_equal(true, platform::set_clipboard({}, {}, std::make_shared<test_image>(), false),
		             "a picture is put on the clipboard", video.describe());
		assert_equal_strict("image/png", joined(offered_types()), "as a PNG");
		assert_equal_strict(bytes_of(picture_pixels), pixels_of(format_of("image/png"), true),
		                    "which holds the pixels, alpha included");

		const auto data = platform::clipboard();
		assert_equal(false, data->has_drop_files(), "no files");
		assert_equal(true, data->has_bitmap(), "a picture");

		const auto bitmap = data->capture_bitmap();
		assert_equal(true, bitmap != nullptr, "the picture is captured");
		assert_equal_strict(bytes_of(picture_pixels), surface_bytes(bitmap->image()),
		                    "and read as its pixels, alpha included");

		const auto saved = bitmap->save(folder, "pasted", true);
		assert_equal(true, saved.success(), "saved", saved.error_message);
		assert_equal(1, static_cast<int>(saved.created_files.files.size()), "one file");
		const auto first = folder.combine_file("pasted.png");
		assert_equal_strict(first.str(), saved.created_files.files.front().str(), "named as asked");
		assert_equal_strict(bytes_of(picture_pixels), pixels_of(read_test_file(first), true), "with the pixels it had");

		const auto again = bitmap->save(folder, "pasted", true);
		assert_equal(true, again.success(), "saved again", again.error_message);
		assert_equal_strict(folder.combine_file("pasted2.png").str(), again.created_files.files.front().str(),
		                    "under a name of its own");

		const auto jpeg = bitmap->save(folder, "pasted", false);
		assert_equal(true, jpeg.success(), "a JPEG asked for", jpeg.error_message);
		assert_equal_strict(folder.combine_file("pasted3.png").str(), jpeg.created_files.files.front().str(),
		                    "is the PNG, as nothing here makes a JPEG");

		const auto direct = data->save_bitmap(folder, "direct", true);
		assert_equal(true, direct.success(), "saved from the data", direct.error_message);
		assert_equal(true, platform::exists(folder.combine_file("direct.png")), "the file");

		std::error_code error;
		auto stages = 0;

		for (const auto& entry : std::filesystem::directory_iterator(std::string(folder.text()), error))
		{
			if (entry.path().extension() == ".tmp") ++stages;
		}

		assert_equal(0, stages, "no stage is left in the folder");
	}

	void should_put_a_png_a_picture_offers_on_the_clipboard_as_it_is()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto folder = temps.next_folder("own-png");
		const auto png = encode_picture(picture_pixels, true);
		const auto image = std::make_shared<png_image>(png);
		assert_equal(true, platform::set_clipboard({}, {}, image, false), "a picture is put on the clipboard",
		             video.describe());
		assert_equal_strict(png, format_of("image/png"), "its own PNG, byte for byte");
		assert_equal(0, image->pixel_requests, "made without its pixels");

		const auto saved = platform::clipboard()->save_bitmap(folder, "own", true);
		assert_equal(true, saved.success(), "pasted", saved.error_message);
		assert_equal_strict(png, read_test_file(folder.combine_file("own.png")), "as it came");
	}

	void should_offer_files_and_a_picture_together()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("both", "x.txt", "payload");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, std::make_shared<test_image>(), false),
		             "files and a picture", video.describe());

		assert_equal_strict("image/png", offered_types().back(), "the picture among what is offered");

		const auto data = platform::clipboard();
		assert_equal(true, data->has_drop_files(), "the files are there");
		assert_equal(true, data->has_bitmap(), "and the picture");
		assert_equal_strict(placed.file.str(), paths_of(*data), "the file");
	}

	void should_not_offer_a_picture_that_cannot_be_made()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		assert_equal(true, platform::set_clipboard({}, {}, std::make_shared<failing_image>(), false),
		             "a picture is offered", video.describe());
		assert_equal_strict("<none>", format_of("image/png"), "and gives nothing when it is asked for");
	}

	void should_paste_a_picture_another_program_put_on_the_clipboard()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto folder = temps.next_folder("foreign-picture");
		const auto png = encode_picture(picture_pixels, true);

		{
			// What follows the PNG in a clipboard's memory is not part of it.
			const foreign_owner owner({{"image/png", png + "junk"}});
			const auto data = platform::clipboard();
			assert_equal(true, data->has_bitmap(), "a PNG is a picture");
			assert_equal(false, data->has_drop_files(), "and not files");

			const auto saved = data->save_bitmap(folder, "from-png", true);
			assert_equal(true, saved.success(), "saved", saved.error_message);
			assert_equal_strict(png, read_test_file(folder.combine_file("from-png.png")), "through its end");
		}

		{
			// A BMP is made a PNG.
			const foreign_owner owner({{"image/bmp", encode_picture(opaque_pixels, false)}});
			const auto data = platform::clipboard();
			assert_equal(true, data->has_bitmap(), "a BMP is a picture");

			const auto saved = data->save_bitmap(folder, "from-bmp", true);
			assert_equal(true, saved.success(), "saved", saved.error_message);
			assert_equal_strict(bytes_of(opaque_pixels),
			                    pixels_of(read_test_file(folder.combine_file("from-bmp.png")), true),
			                    "as a PNG with its pixels");
			const auto bitmap = data->capture_bitmap();
			assert_equal_strict(bytes_of(opaque_pixels), surface_bytes(bitmap ? bitmap->image() : nullptr),
			                    "which are read as they are");
		}

		{
			// A BMP keeps no alpha, whatever its fourth byte says.
			const foreign_owner owner({{"image/bmp", encode_picture(picture_pixels, false)}});
			const auto bitmap = platform::clipboard()->capture_bitmap();
			assert_equal_strict(bytes_of(opaque_pixels), surface_bytes(bitmap ? bitmap->image() : nullptr),
			                    "so its pixels are read opaque");
		}

		{
			// A PNG is preferred where both are there.
			const foreign_owner owner({{"image/bmp", encode_picture(opaque_pixels, false)}, {"image/png", png}});
			const auto saved = platform::clipboard()->save_bitmap(folder, "both", true);
			assert_equal(true, saved.success(), "saved", saved.error_message);
			assert_equal_strict(png, read_test_file(folder.combine_file("both.png")), "the PNG as it came");
		}

		{
			const foreign_owner owner({{"image/png", "this is not a PNG"}});
			const auto data = platform::clipboard();
			assert_equal(true, data->has_bitmap(), "what is offered as one is a picture");
			assert_equal(true, data->capture_bitmap() == nullptr, "until it is read and is not");
			assert_equal(false, data->save_bitmap(folder, "bad", true).success(), "and it cannot be saved");
			assert_equal(false, platform::exists(folder.combine_file("bad.png")), "nothing is made of it");
		}

		{
			const foreign_owner owner({{"image/bmp", "this is not a BMP"}});
			assert_equal(true, platform::clipboard()->capture_bitmap() == nullptr, "nor is it a BMP");
		}
	}
}

void register_clipboard_tests(test_registry& tests)
{
	tests.add("Should spell a native path as core reads it", should_spell_a_native_path_as_core_reads_it);
	tests.add("Should write the paths as text", should_write_the_paths_as_text);
	tests.add("Should list folders before files as the Windows clipboard does",
	          should_list_folders_before_files_as_the_windows_clipboard_does);
	tests.add("Should answer nothing without a display", should_answer_nothing_without_a_display);
	tests.add("Should put files on the clipboard for the file managers to paste",
	          should_put_files_on_the_clipboard_for_the_file_managers_to_paste);
	tests.add("Should read a cut back as one", should_read_a_cut_back_as_one);
	tests.add("Should put nothing on the clipboard for an empty request",
	          should_put_nothing_on_the_clipboard_for_an_empty_request);
	tests.add("Should not reach the clipboard from another thread", should_not_reach_the_clipboard_from_another_thread);
	tests.add("Should move what was cut and empty the clipboard it was pasted from",
	          should_move_what_was_cut_and_empty_the_clipboard_it_was_pasted_from);
	tests.add("Should copy what was copied and name what it collides with",
	          should_copy_what_was_copied_and_name_what_it_collides_with);
	tests.add("Should copy a cut when asked to copy or link", should_copy_a_cut_when_asked_to_copy_or_link);
	tests.add("Should leave a file cut and pasted into its own folder where it is",
	          should_leave_a_file_cut_and_pasted_into_its_own_folder_where_it_is);
	tests.add("Should not empty a clipboard another program has filled since",
	          should_not_empty_a_clipboard_another_program_has_filled_since);
	tests.add("Should say why a paste fails and keep what it made", should_say_why_a_paste_fails_and_keep_what_it_made);
	tests.add("Should put a picture on the clipboard as a PNG and paste it as one",
	          should_put_a_picture_on_the_clipboard_as_a_png_and_paste_it_as_one);
	tests.add("Should put a PNG a picture offers on the clipboard as it is",
	          should_put_a_png_a_picture_offers_on_the_clipboard_as_it_is);
	tests.add("Should offer files and a picture together", should_offer_files_and_a_picture_together);
	tests.add("Should not offer a picture that cannot be made", should_not_offer_a_picture_that_cannot_be_made);
	tests.add("Should paste a picture another program put on the clipboard",
	          should_paste_a_picture_another_program_put_on_the_clipboard);
}
