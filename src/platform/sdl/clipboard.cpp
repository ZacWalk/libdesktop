// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The file and image clipboard over the one SDL holds: files and folders put on it, copied or cut, in the
// formats the desktop's file managers read - which the clipboard seams of system.h name - and as text; what a paste
// finds there; a picture as PNG; and the files of a drop, which a window is handed as the clipboard is. The text
// clipboard the event loop installs is in posix/desktop.cpp.

#include "clipboard_internal.h"
#include "../posix/system.h"

#include <SDL3/SDL.h>

///////////////////////////////////////////////////////////////////////////////////////////////////
// Paths
///////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<core::file_path> platform::sdl_detail::file_path_from_native(std::string_view path)
{
	while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
	if (path.empty() || path.front() != '/' || path.contains('\0')) return std::nullopt;

	// core reads either slash as a separator and has one form for a folder, so a path it spells differently is
	// a path it would send to the wrong place.
	core::file_path result(path);
	if (result.pack() != path) return std::nullopt;
	return result;
}

std::string platform::sdl_detail::build_path_text(const std::span<const std::string> paths)
{
	std::string result;

	for (const auto& path : paths)
	{
		if (!result.empty()) result += '\n';
		result += path;
	}

	return result;
}

std::vector<std::string> platform::sdl_detail::clipboard_paths(const std::vector<core::file_path>& files,
                                                               const std::vector<core::folder_path>& folders)
{
	std::vector<std::string> result;
	result.reserve(folders.size() + files.size());

	// A path that is not absolute has no file: URI - its first part would be read as a host.
	const auto add = [&result](std::string path)
	{
		if (path.starts_with('/')) result.push_back(std::move(path));
	};

	for (const auto& folder : folders) add(std::string(folder.text()));
	for (const auto& file : files) add(file.str());

	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The files of a clipboard or a drop
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	bool same_folder(const core::folder_path a, const core::folder_path b)
	{
		std::error_code error;
		return std::filesystem::equivalent(std::string(a.text()), std::string(b.text()), error) && !error;
	}

	// What became of one item copied or moved into a folder. The destination is named as a file, a folder's too: the
	// way the Windows shell lists what it made, which callers pair with what they gave.
	struct placed_item
	{
		platform::file_op_result result;
		core::file_path landed;
		// A move to the folder the item was in, which changed nothing.
		bool unchanged = false;
	};

	placed_item place_item(const core::file_path& item, const core::folder_path folder, const bool is_move)
	{
		const auto is_folder = platform::is_directory(item);
		const core::folder_path source(item.pack());

		// Moving an item to the folder it is in changes nothing, as in a file manager; a copy of it is a twin.
		if (is_move && same_folder(is_folder ? source.parent() : item.folder(), folder))
		{
			return {platform::file_op_result{platform::file_op_result_code::ok}, item, true};
		}

		placed_item placed;
		placed.result = is_folder ? platform::move_or_copy({}, {source}, folder, is_move)
		                          : platform::move_or_copy({item}, {}, folder, is_move);

		const auto& made = placed.result.created_files;
		if (!made.folders.empty()) placed.landed = core::file_path(made.folders.front().text().sv());
		else if (!made.files.empty()) placed.landed = made.files.front();
		return placed;
	}
}

platform::sdl_detail::file_list_data::file_list_data(std::vector<core::file_path> paths, const bool cut) :
	_paths(std::move(paths)), _cut(cut)
{
}

bool platform::sdl_detail::file_list_data::has_drop_files() const
{
	return !_paths.empty();
}

platform::clipboard_data::description platform::sdl_detail::file_list_data::files_description() const
{
	description result;
	result.count = static_cast<int>(_paths.size());
	result.preferred_drop_effect = _cut ? platform::drop_effect::move : platform::drop_effect::copy;

	if (!_paths.empty())
	{
		result.first_name = _paths.front().str();
		result.has_readonly = std::ranges::any_of(_paths, [](const core::file_path& path)
		{ return platform::file_attributes(path).is_readonly; });
	}

	return result;
}

core::file_path platform::sdl_detail::file_list_data::first_path() const
{
	return _paths.empty() ? core::file_path{} : _paths.front();
}

std::vector<core::file_path> platform::sdl_detail::file_list_data::drop_paths() const
{
	return _paths;
}

platform::file_op_result platform::sdl_detail::file_list_data::drop_files(const core::folder_path save_path,
                                                                          const platform::drop_effect effect)
{
	if (_paths.empty()) return {};

	// Only a move is a move, however it came to be asked for: a link is a copy, as on Windows.
	const auto is_move = effect == platform::drop_effect::move || (effect == platform::drop_effect::none && _cut);
	platform::file_op_result result{platform::file_op_result_code::ok};
	auto changed = false;

	for (const auto& path : _paths)
	{
		auto placed = place_item(path, save_path, is_move);
		if (!placed.landed.is_empty()) result.created_files.files.push_back(placed.landed);

		if (placed.result.failed())
		{
			result.code = placed.result.code;
			result.error_message = std::move(placed.result.error_message);
			result.error = placed.result.error;
			return result;
		}

		changed = changed || (is_move && !placed.unchanged);
	}

	// A cut pasted where it already was is still to be pasted where it is wanted.
	if (changed) moved();
	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What SDL holds
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	using namespace platform::sdl_detail;

	// SDL's clipboard belongs to the thread that runs its video: the display is not ours to reach from another.
	bool clipboard_reachable()
	{
		return platform::is_ui_thread() && (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0;
	}

	// An SDL surface as a PNG file, whole, or nothing where SDL cannot write one.
	std::string encode_png(SDL_Surface* const surface)
	{
		auto* const stream = SDL_IOFromDynamicMem();
		if (!stream) return {};

		std::string result;

		if (SDL_SavePNG_IO(surface, stream, false))
		{
			const auto size = SDL_GetIOSize(stream);
			const auto* const bytes = static_cast<const char*>(
				SDL_GetPointerProperty(SDL_GetIOProperties(stream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));
			if (bytes && size > 0) result.assign(bytes, static_cast<size_t>(size));
		}

		SDL_CloseIO(stream);
		return result;
	}

	// Whether this SDL can write a PNG: it cannot where it was built without the image code its writer uses.
	bool png_encoding_available()
	{
		static const bool available = []
		{
			std::array<uint8_t, 4> pixel{};
			auto* const surface = SDL_CreateSurfaceFrom(1, 1, SDL_PIXELFORMAT_BGRA32, pixel.data(), 4);
			if (!surface) return false;

			const auto png = encode_png(surface);
			SDL_DestroySurface(surface);
			return !png.empty();
		}();

		return available;
	}

	// The picture as PNG bytes: its own where it offers them, else written from its pixels.
	std::string png_of(const platform::clipboard_image& image)
	{
		if (image.offers_png())
		{
			const auto png = image.png();
			return {reinterpret_cast<const char*>(png.data()), png.size()};
		}

		const auto size = image.dimensions();
		if (size.cx <= 0 || size.cy <= 0 || size.cx > 65536 || size.cy > 65536)
		{
			throw std::invalid_argument("Invalid image dimensions");
		}

		const auto stride = static_cast<size_t>(size.cx) * 4;
		const auto bytes = stride * static_cast<size_t>(size.cy);
		if (bytes > UINT32_MAX) throw std::invalid_argument("Image too large");

		// Zeroed: write_pixels fills what the picture has, and nothing it leaves is left to what was in memory.
		std::vector<uint8_t> pixels(bytes);
		image.write_pixels(pixels);

		auto* const surface = SDL_CreateSurfaceFrom(size.cx, size.cy, SDL_PIXELFORMAT_BGRA32, pixels.data(),
		                                            static_cast<int>(stride));
		if (!surface) throw std::runtime_error(SDL_GetError());

		const core::scope_exit destroy([surface] { SDL_DestroySurface(surface); });
		auto png = encode_png(surface);
		if (png.empty()) throw std::runtime_error(SDL_GetError());
		return png;
	}

	// A BMP as PNG bytes, or nothing where either file is not one SDL can read or write.
	std::string png_of_bmp(const std::string_view bmp)
	{
		auto* const stream = SDL_IOFromConstMem(bmp.data(), bmp.size());
		auto* const surface = stream ? SDL_LoadBMP_IO(stream, true) : nullptr;
		if (!surface) return {};

		auto png = encode_png(surface);
		SDL_DestroySurface(surface);
		return png;
	}

	// The length of the PNG file at the start of bytes, through its IEND chunk; the data a clipboard hands over can run
	// past it. None when they are not a PNG file's.
	size_t png_file_size(const std::string_view bytes)
	{
		static constexpr std::string_view signature = "\x89PNG\r\n\x1a\n";
		if (!bytes.starts_with(signature)) return 0;

		auto at = signature.size();

		while (bytes.size() - at >= 12)
		{
			const auto* const chunk = reinterpret_cast<const uint8_t*>(bytes.data()) + at;
			const auto length = static_cast<size_t>(chunk[0]) << 24 | static_cast<size_t>(chunk[1]) << 16 |
			                    static_cast<size_t>(chunk[2]) << 8 | chunk[3];
			if (length > bytes.size() - at - 12) return 0;

			const auto is_end = bytes.substr(at + 4, 4) == "IEND";
			at += 12 + length;
			if (is_end) return at;
		}

		return 0;
	}

	// A picture saved under a name of its own - name, then name2, name3 - through a stage in the same folder, published
	// only once it is whole, so a write that fails leaves nothing behind.
	platform::file_op_result save_pasted_picture(const core::folder_path folder, const std::string_view name,
	                                             const std::string_view ext, const std::string_view bytes)
	{
		constexpr int max_names = 100;
		platform::file_op_result result;

		if (name.empty())
		{
			result.error_message = "Invalid filename";
			return result;
		}

		const auto stage_path = platform::temp_file(".tmp", folder);
		const core::scope_exit remove_stage([stage_path] { platform::delete_file(stage_path); });

		{
			const auto stage = platform::open_file(stage_path, platform::file_open_mode::create_new);

			if (!stage || stage->write(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()) != bytes.size() ||
			    !stage->flush())
			{
				result.error_message = platform::text().error_save_image;
				return result;
			}
		}

		for (auto i = 1; i < max_names; ++i)
		{
			const auto path = i == 1 ? core::file_path(folder, name, ext)
			                         : core::file_path(folder, std::format("{}{}", name, i), ext);
			const auto moved = platform::move_file(stage_path, path, true);

			if (moved.success())
			{
				result = moved;
				result.created_files.files.push_back(path);
				return result;
			}

			if (moved.code != platform::file_op_result_code::already_exists) break;
		}

		result.error_message = platform::text().error_save_image;
		return result;
	}

	// A picture a paste found: the bytes of its file, taken when it was asked for, since the clipboard may change
	// before they are saved. Saved as a PNG, which loses nothing of what was copied; nothing here makes a JPEG, so one
	// asked for is the PNG too, as it is on Windows when a PNG is all the clipboard held.
	class pasted_picture final : public platform::clipboard_bitmap
	{
		std::string _bytes;
		bool _is_png;

	public:
		pasted_picture(std::string bytes, const bool is_png) : _bytes(std::move(bytes)), _is_png(is_png) {}

		platform::file_op_result save(const core::folder_path save_path, const std::string_view name, bool) override
		{
			const auto png = _is_png ? _bytes : png_of_bmp(_bytes);

			if (png.empty())
			{
				platform::file_op_result result;
				result.error_message = platform::text().error_save_image;
				return result;
			}

			return save_pasted_picture(save_path, name, "png", png);
		}

		// A BMP, which carries no alpha, is opaque however its fourth byte reads.
		core::surface_ptr image() const override
		{
			auto surface = platform::load_image_memory(
				{reinterpret_cast<const uint8_t*>(_bytes.data()), _bytes.size()});
			if (surface && !_is_png)
			{
				const auto extent = surface->dimensions();
				for (int y = 0; y < extent.cy; ++y)
				{
					auto* const line = reinterpret_cast<uint32_t*>(surface->pixels_line(y));
					for (int x = 0; x < extent.cx; ++x) line[x] |= 0xff000000u;
				}
			}
			return surface;
		}
	};

	// The formats the clipboard offers: what the last owner said it can give, which for a clipboard that is another
	// program's SDL learns when the owner changes.
	class offered_formats
	{
		char** _types = nullptr;
		size_t _count = 0;

	public:
		offered_formats()
		{
			size_t count = 0;
			_types = SDL_GetClipboardMimeTypes(&count);
			if (_types) _count = count;
		}

		~offered_formats() { SDL_free(_types); }

		offered_formats(const offered_formats&) = delete;
		offered_formats& operator=(const offered_formats&) = delete;

		bool has(const std::string_view type) const
		{
			for (size_t i = 0; i < _count; ++i)
			{
				if (_types[i] && type == _types[i]) return true;
			}

			return false;
		}
	};

	// One format's data, empty where there is none.
	std::string read_format(const std::string_view type)
	{
		const std::string name(type);
		size_t size = 0;
		auto* const data = SDL_GetClipboardData(name.c_str(), &size);
		if (!data) return {};

		std::string result(static_cast<const char*>(data), size);
		SDL_free(data);
		return result;
	}

	// What the clipboard holds in each of the formats files travel in, in the order the seam names them, and empty for
	// one it does not offer.
	std::vector<std::string> read_file_formats(const offered_formats& offered)
	{
		std::vector<std::string> held;

		for (const auto format : platform::sys::file_formats())
			held.push_back(offered.has(format) ? read_format(format) : std::string{});

		return held;
	}

	// What a paste finds on the clipboard: the files it lists, as they were when it was asked, and whether it holds a
	// picture, which is read only if it is wanted.
	class sdl_clipboard_data final : public file_list_data
	{
		std::vector<std::string> _formats;
		std::string _image_type;

	public:
		sdl_clipboard_data(std::vector<core::file_path> paths, const bool cut, std::vector<std::string> formats,
		                   std::string image_type) :
			file_list_data(std::move(paths), cut), _formats(std::move(formats)), _image_type(std::move(image_type))
		{
		}

		bool has_bitmap() const override { return !_image_type.empty(); }

		platform::clipboard_bitmap_ptr capture_bitmap() override
		{
			if (_image_type.empty() || !clipboard_reachable()) return nullptr;

			auto bytes = read_format(_image_type);

			if (_image_type == mime_png)
			{
				const auto length = png_file_size(bytes);

				if (length == 0)
				{
					core::log("clipboard", "The picture on the clipboard is not a PNG file");
					return nullptr;
				}

				bytes.resize(length);
				return std::make_shared<pasted_picture>(std::move(bytes), true);
			}

			if (!bytes.starts_with("BM"))
			{
				core::log("clipboard", "The picture on the clipboard is not a BMP file");
				return nullptr;
			}

			return std::make_shared<pasted_picture>(std::move(bytes), false);
		}

		platform::file_op_result save_bitmap(const core::folder_path save_path, const std::string_view name,
		                                     const bool as_png) override
		{
			const auto bitmap = capture_bitmap();
			return bitmap ? bitmap->save(save_path, name, as_png) : platform::file_op_result{};
		}

	protected:
		// Paths moved off a clipboard are not there to be pasted again: where it still holds what was pasted, it is
		// emptied, as the file managers empty it after pasting a cut. One that another program has filled since is not
		// ours to empty.
		void moved() override
		{
			if (!clipboard_reachable() || std::ranges::all_of(_formats, &std::string::empty)) return;

			if (read_file_formats(offered_formats{}) == _formats && !SDL_ClearClipboardData())
			{
				core::log("clipboard", std::format("The clipboard could not be emptied: {}", SDL_GetError()));
			}
		}
	};

	// What was put on the clipboard for files and a picture, which SDL asks for in the form a paste wants it, on the UI
	// thread. SDL keeps what it is given only until it asks again, so the last answer is kept here.
	class clipboard_offer
	{
		std::vector<std::string> _paths;
		bool _cut;
		platform::clipboard_image_ptr _image;
		std::vector<std::string> _types;
		std::string _answer;

		std::string bytes_for(const std::string_view type) const
		{
			if (std::ranges::find(platform::sys::file_formats(), type) != platform::sys::file_formats().end())
				return platform::sys::file_format_data(type, _cut, _paths);
			if (type == mime_png) return png_of(*_image);
			return build_path_text(_paths);
		}

	public:
		clipboard_offer(std::vector<std::string> paths, const bool cut, platform::clipboard_image_ptr image) :
			_paths(std::move(paths)), _cut(cut), _image(std::move(image))
		{
			if (!_paths.empty())
			{
				for (const auto format : platform::sys::file_formats()) _types.emplace_back(format);
				for (const auto type : {mime_text_utf8, mime_text, mime_utf8_string}) _types.emplace_back(type);
			}

			if (_image) _types.emplace_back(mime_png);
		}

		// The formats to give SDL, which copies them.
		std::vector<const char*> formats() const
		{
			std::vector<const char*> result;
			result.reserve(_types.size());
			for (const auto& type : _types) result.push_back(type.c_str());
			return result;
		}

		const void* data(const std::string_view type, size_t& size)
		{
			size = 0;
			if (std::ranges::find(_types, type) == _types.end()) return nullptr;

			try
			{
				_answer = bytes_for(type);
			}
			catch (const std::exception& e)
			{
				core::log("clipboard", std::format("The {} for a paste could not be made: {}", type, e.what()));
				_answer.clear();
			}

			size = _answer.size();
			return _answer.empty() ? nullptr : _answer.data();
		}
	};

	const void* SDLCALL offer_data(void* const userdata, const char* const type, size_t* const size)
	{
		*size = 0;
		return userdata && type ? static_cast<clipboard_offer*>(userdata)->data(type, *size) : nullptr;
	}

	void SDLCALL offer_released(void* const userdata)
	{
		delete static_cast<clipboard_offer*>(userdata);
	}
}

platform::clipboard_data_ptr platform::clipboard()
{
	if (!clipboard_reachable())
	{
		core::log("clipboard", "The clipboard is read on the UI thread, with a display open");
		return std::make_shared<sdl_clipboard_data>(std::vector<core::file_path>{}, false, std::vector<std::string>{},
		                                            std::string{});
	}

	const offered_formats offered;
	auto formats = read_file_formats(offered);
	const auto native_files = sys::get_native_clipboard_files();
	const auto named = native_files ? *native_files : sys::files_named(formats);

	std::vector<core::file_path> paths;
	paths.reserve(named.paths.size());

	for (const auto& path : named.paths)
	{
		if (auto converted = file_path_from_native(path)) paths.push_back(*converted);
		else core::log("clipboard", std::format("The path {} on the clipboard is not one this reads", path));
	}

	// A PNG is saved as it came; a BMP is made a PNG, which needs SDL to write one.
	std::string image_type;
	if (offered.has(mime_png)) image_type = mime_png;
	else if (offered.has(mime_bmp) && png_encoding_available()) image_type = mime_bmp;

	return std::make_shared<sdl_clipboard_data>(std::move(paths), named.cut, std::move(formats), std::move(image_type));
}

bool platform::set_clipboard(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders,
                             clipboard_image_ptr image, const bool is_move)
{
	auto paths = clipboard_paths(files, folders);

	if (paths.size() != files.size() + folders.size())
	{
		core::log("clipboard", "A path that is not absolute was left off the clipboard");
	}

	if (!clipboard_reachable())
	{
		core::log("clipboard", "The clipboard is set on the UI thread, with a display open");
		return false;
	}

	// An image that is not its own PNG is written as one, which this SDL may not be able to do.
	if (image && !image->offers_png() && !png_encoding_available())
	{
		core::log_once("clipboard", "This SDL cannot write a PNG, so a picture is not put on the clipboard");
		image.reset();
	}

	if (paths.empty() && !image)
	{
		core::log("clipboard", "There was nothing to put on the clipboard");
		return false;
	}

	if (!paths.empty() && !image)
	{
		if (const auto native_result = sys::set_native_clipboard_files(is_move, paths)) return *native_result;
	}

	auto offer = std::make_unique<clipboard_offer>(std::move(paths), is_move, std::move(image));
	const auto formats = offer->formats();

	// SDL has the offer from the moment it is set, and gives it back through offer_released when it lets it go, even
	// where it could not make the offer the system's.
	const auto set = SDL_SetClipboardData(&offer_data, &offer_released, offer.release(), formats.data(),
	                                      formats.size());

	if (!set)
	{
		core::log("clipboard", std::format("SDL could not set the clipboard: {}", SDL_GetError()));
		return false;
	}

	return true;
}
