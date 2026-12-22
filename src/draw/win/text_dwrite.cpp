// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The DirectWrite text host, Windows: DirectWrite lays text out, rasterises glyphs, breaks lines and names
// families behind draw's host table. Its functions are C; the DirectWrite code behind them is C++, and each function
// catches every exception at its edge, so none crosses into C. Its memory is one block from the caller's allocator, of
// a size fixed here: the host's record, its faces' names and a scratch each call works in and drops whole when it
// returns. What DirectWrite and COM allocate is theirs. A fenced file of libdesktop::draw_native, the one C++ adapter.

#include "libdesktop/draw/text_dwrite.h"

#include "libdesktop/draw/text_host.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory_resource>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <wchar.h>

using Microsoft::WRL::ComPtr;

namespace
{
	using pmr_string = std::pmr::string;
	using pmr_wstring = std::pmr::wstring;
	template <typename T> using pmr_vector = std::pmr::vector<T>;

	constexpr int32_t glyph_spacing = 2;
	constexpr uint32_t lead_surrogate_min = 0xD800;
	constexpr uint32_t lead_surrogate_max = 0xDBFF;
	constexpr uint32_t trail_surrogate_min = 0xDC00;
	constexpr uint32_t trail_surrogate_max = 0xDFFF;
	constexpr uint32_t lead_offset = lead_surrogate_min - (0x10000 >> 10);

	// The host's memory. Faces and their names last as long as the host; a call's scratch lasts that call. Exceeding
	// max_faces throws face_limit_error (DD_LIMIT), and outgrowing scratch throws std::bad_alloc (DD_NO_MEMORY).
	constexpr size_t max_faces = 512;
	constexpr size_t names_bytes = size_t{1} << 20;
	constexpr size_t scratch_bytes = size_t{8} << 20;
	constexpr size_t icon_stream_slots = 16;
	constexpr size_t icon_enumerator_slots = 4;
	constexpr size_t icon_registry_slots = 32;

	struct face_limit_error
	{
	};

	bool is_lead(const uint32_t cp)
	{
		return cp >= lead_surrogate_min && cp <= lead_surrogate_max;
	}

	bool is_trail(const uint32_t cp)
	{
		return cp >= trail_surrogate_min && cp <= trail_surrogate_max;
	}

	// The next code point of UTF-8: a malformed lead byte is a '?', and a truncated sequence is a zero that takes the
	// rest of the text.
	uint32_t pop_utf8(const uint8_t* const p, const size_t n, size_t& i)
	{
		const uint8_t lead = p[i++];
		if (lead < 0x80) return lead;

		size_t extra = 0;
		uint32_t cp = 0;
		if (lead >> 5 == 0x6)
		{
			extra = 1;
			cp = lead & 0x1Fu;
		}
		else if (lead >> 4 == 0xE)
		{
			extra = 2;
			cp = lead & 0x0Fu;
		}
		else if (lead >> 3 == 0x1E)
		{
			extra = 3;
			cp = lead & 0x0Fu;
		}
		else
		{
			return '?';
		}

		if (n - i < extra)
		{
			i = n;
			return 0;
		}
		for (size_t k = 0; k < extra; ++k) cp = (cp << 6) | (p[i++] & 0x3Fu);
		return cp;
	}

	// A call's scratch: the host's scratch block, handed out from its start to this call alone. What a call makes in it
	// is destroyed before the call returns, so the next call starts again from the block's beginning.
	class call_memory
	{
	public:
		call_memory(void* const block, const size_t bytes) : memory_(block, bytes, std::pmr::null_memory_resource()) {}
		call_memory(const call_memory&) = delete;
		call_memory& operator=(const call_memory&) = delete;

		std::pmr::memory_resource* get() { return &memory_; }

	private:
		std::pmr::monotonic_buffer_resource memory_;
	};

	// The text as UTF-16, with the two maps between its offsets: a UTF-16 index to the UTF-8 byte it begins at, and a
	// UTF-8 byte to the UTF-16 index of the character holding it. Both maps have one entry past the end.
	struct text_units
	{
		explicit text_units(std::pmr::memory_resource* const mr) : units(mr), to8(mr), to16(mr) {}
		text_units(const text_units&) = delete;
		text_units& operator=(const text_units&) = delete;
		text_units(text_units&&) noexcept = default;

		pmr_wstring units;
		pmr_vector<uint32_t> to8;
		pmr_vector<uint32_t> to16;
	};

	void fill_range(pmr_vector<uint32_t>& values, const size_t from, const size_t to, const uint32_t value)
	{
		for (size_t k = from; k < to; ++k) values[k] = value;
	}

	text_units make_text_units(const dd_string text, std::pmr::memory_resource* const mr)
	{
		text_units t(mr);
		const size_t n = text.len;
		t.units.reserve(n);
		t.to8.reserve(n + 1);
		t.to16.assign(n + 1, 0);

		size_t i = 0;
		while (i < n)
		{
			const size_t start = i;
			const uint32_t cp = pop_utf8(text.p, n, i);
			const auto unit = static_cast<uint32_t>(t.units.size());

			if (cp > 0xFFFF)
			{
				t.units.push_back(static_cast<wchar_t>((cp >> 10) + lead_offset));
				t.units.push_back(static_cast<wchar_t>((cp & 0x3FF) + trail_surrogate_min));
				t.to8.push_back(static_cast<uint32_t>(start));
				t.to8.push_back(static_cast<uint32_t>(start));
				fill_range(t.to16, start, i, unit);
				continue;
			}

			// A surrogate has no UTF-8 form of its own. A lead followed by a trail is kept as the pair it means; any
			// other is U+FFFD.
			if (is_lead(cp) && i < n)
			{
				size_t next_end = i;
				const uint32_t next = pop_utf8(text.p, n, next_end);
				if (is_trail(next))
				{
					t.units.push_back(static_cast<wchar_t>(cp));
					t.to8.push_back(static_cast<uint32_t>(start));
					fill_range(t.to16, start, i, unit);
					t.units.push_back(static_cast<wchar_t>(next));
					t.to8.push_back(static_cast<uint32_t>(i));
					fill_range(t.to16, i, next_end, unit + 1);
					i = next_end;
					continue;
				}
			}

			const uint32_t value = is_lead(cp) || is_trail(cp) ? 0xFFFD : cp;
			t.units.push_back(static_cast<wchar_t>(value));
			t.to8.push_back(static_cast<uint32_t>(start));
			fill_range(t.to16, start, i, unit);
		}

		t.to8.push_back(static_cast<uint32_t>(n));
		t.to16[n] = static_cast<uint32_t>(t.units.size());
		return t;
	}

	// The UTF-16 index of the first character boundary at or after a UTF-8 byte: where a span's end falls.
	uint32_t utf16_at_or_after(const text_units& t, const size_t byte)
	{
		const size_t n = t.to16.size() - 1;
		size_t b = byte;
		while (b < n && static_cast<size_t>(t.to8[t.to16[b]]) != b) ++b;
		return b >= n ? static_cast<uint32_t>(t.units.size()) : t.to16[b];
	}

	bool is_hard_break(const wchar_t unit)
	{
		return unit == 0x000A || unit == 0x000D || unit == 0x2029;
	}

	pmr_wstring wide_of(const dd_string text, std::pmr::memory_resource* const mr)
	{
		return std::move(make_text_units(text, mr).units);
	}

	void append_utf8(pmr_string& out, const uint32_t cp)
	{
		if (cp < 0x80)
		{
			out.push_back(static_cast<char>(cp));
		}
		else if (cp < 0x800)
		{
			out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
		else if (cp < 0x10000)
		{
			out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
		else
		{
			out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
	}

	// UTF-16 as UTF-8: a lone surrogate is U+FFFD.
	void append_utf8_of_utf16(pmr_string& out, const std::wstring_view s)
	{
		for (size_t i = 0; i < s.size(); ++i)
		{
			uint32_t cp = static_cast<uint16_t>(s[i]);
			if (is_lead(cp))
			{
				if (i + 1 < s.size() && is_trail(static_cast<uint16_t>(s[i + 1])))
				{
					const auto trail = static_cast<uint16_t>(s[++i]);
					cp = 0x10000 + ((cp - lead_surrogate_min) << 10) + (trail - trail_surrogate_min);
				}
				else
				{
					cp = 0xFFFD;
				}
			}
			else if (is_trail(cp))
			{
				cp = 0xFFFD;
			}
			append_utf8(out, cp);
		}
	}

	std::string_view utf8_view(const dd_string text)
	{
		return text.len == 0 ? std::string_view{} : std::string_view(reinterpret_cast<const char*>(text.p), text.len);
	}

	dd_string string_of_view(const std::string_view text)
	{
		return dd_string{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
	}

	bool equals(const dd_string text, const char* const literal)
	{
		const size_t n = std::strlen(literal);
		return text.len == n && (n == 0 || std::memcmp(text.p, literal, n) == 0);
	}

	// n * num / den rounded half up. A zero denominator is -1.
	int32_t mul_div_round(const int64_t n, const int64_t num, const int64_t den)
	{
		return static_cast<int32_t>(den != 0 ? (n * num + den / 2) / den : -1);
	}

	// A float rounded up to a whole number.
	int round_up_float(const float d)
	{
		if (!std::isnormal(d)) return 0;
		return static_cast<int>(d < 0.0f ? std::floor(d) : std::ceil(d));
	}

	// Writes text into out when it fits, and sets *len to its length either way.
	dd_status write_text(const std::string_view text, const dd_slice_u8 out, size_t* const len)
	{
		*len = text.size();
		if (text.size() > out.len) return DD_TOO_SMALL;
		if (!text.empty()) std::memcpy(out.p, text.data(), text.size());
		return DD_OK;
	}

	// The status a C-facing call returns when the C++ behind it threw: memory ran out, or DirectWrite failed some other
	// way.
	dd_status exception_status() noexcept
	{
		try
		{
			throw;
		}
		catch (const face_limit_error&)
		{
			return DD_LIMIT;
		}
		catch (const std::bad_alloc&)
		{
			return DD_NO_MEMORY;
		}
		catch (...)
		{
			return DD_IO;
		}
	}

	// The whole-pixel rule: a monospaced face whose 'i', 'M', 'W' and '0' advance alike is set at the size where each
	// advances a whole pixel, so a run of text stays on the grid its measured characters are set on.
	float whole_pixel_size(IDWriteFontFace* const face, const float em)
	{
		DWRITE_FONT_METRICS metrics{};
		face->GetMetrics(&metrics);
		constexpr std::array<UINT32, 4> letters{U'i', U'M', U'W', U'0'};
		std::array<UINT16, letters.size()> glyphs{};
		std::array<DWRITE_GLYPH_METRICS, letters.size()> advances{};
		if (metrics.designUnitsPerEm == 0 ||
		    FAILED(face->GetGlyphIndices(letters.data(), static_cast<UINT32>(letters.size()), glyphs.data())) ||
		    std::ranges::find(glyphs, UINT16{0}) != glyphs.end() ||
		    FAILED(face->GetDesignGlyphMetrics(glyphs.data(), static_cast<UINT32>(glyphs.size()), advances.data())))
			return em;

		const auto advance = advances[0].advanceWidth;
		if (advance == 0 || std::ranges::any_of(advances, [advance](const DWRITE_GLYPH_METRICS& m)
		{ return m.advanceWidth != advance; }))
			return em;

		const auto units = static_cast<float>(metrics.designUnitsPerEm);
		const auto whole = std::max(1.0f, std::round(em * static_cast<float>(advance) / units));
		constexpr auto hair = 1.0f / 4096.0f;
		return (whole - hair) * units / static_cast<float>(advance);
	}

	// A face's identity: its files' reference keys, its index and its simulations. Two faces with one identity draw the
	// same glyphs, so a glyph run's face finds the entry made for it whichever object DirectWrite handed over. A face
	// whose files cannot be named is told apart by its address, which its entry keeps from being reused.
	pmr_string font_fingerprint(IDWriteFontFace* const face, std::pmr::memory_resource* const mr)
	{
		const auto by_address = [face, mr]
		{
			pmr_string key(1, 'p', mr);
			const IDWriteFontFace* const address = face;
			key.append(reinterpret_cast<const char*>(&address), sizeof address);
			return key;
		};

		UINT32 count = 0;
		if (FAILED(face->GetFiles(&count, nullptr)) || count == 0) return by_address();

		pmr_vector<IDWriteFontFile*> raw(count, nullptr, mr);
		pmr_vector<ComPtr<IDWriteFontFile>> files(raw.size(), mr);
		const auto got = face->GetFiles(&count, raw.data());
		for (size_t k = 0; k < raw.size(); ++k) files[k].Attach(raw[k]);
		if (FAILED(got)) return by_address();

		pmr_string key(1, 'f', mr);
		for (const auto& file : files)
		{
			const void* reference = nullptr;
			UINT32 size = 0;
			if (file.Get() == nullptr || FAILED(file->GetReferenceKey(&reference, &size)) ||
			    (reference == nullptr && size != 0))
				return by_address();
			key.append(reinterpret_cast<const char*>(&size), sizeof size);
			if (size != 0) key.append(static_cast<const char*>(reference), size);
		}

		const auto index = face->GetIndex();
		const auto simulations = static_cast<uint32_t>(face->GetSimulations());
		const auto type = static_cast<uint32_t>(face->GetType());
		key.append(reinterpret_cast<const char*>(&index), sizeof index);
		key.append(reinterpret_cast<const char*>(&simulations), sizeof simulations);
		key.append(reinterpret_cast<const char*>(&type), sizeof type);
		return key;
	}

	// The icon font bytes registry. DirectWrite's loaders are process-wide and cache collections by key, so each
	// registration takes a fresh monotonic key; destroying one host never clears another host's registered bytes.
	struct icon_registry_entry
	{
		uint32_t key = 0;
		dd_view_u8 bytes{};
	};

	struct icon_registry
	{
		SRWLOCK lock = SRWLOCK_INIT;
		uint32_t next_key = 1;
		size_t next_slot = 0;
		std::array<icon_registry_entry, icon_registry_slots> entries{};
	};

	icon_registry& icons_registry()
	{
		static icon_registry reg;
		return reg;
	}

	uint32_t register_icon_bytes(const dd_view_u8 bytes)
	{
		auto& reg = icons_registry();
		AcquireSRWLockExclusive(&reg.lock);
		uint32_t key = reg.next_key++;
		if (key == 0) key = reg.next_key++;
		reg.entries[reg.next_slot] = icon_registry_entry{key, bytes};
		reg.next_slot = (reg.next_slot + 1) % icon_registry_slots;
		ReleaseSRWLockExclusive(&reg.lock);
		return key;
	}

	dd_view_u8 lookup_icon_bytes(const uint32_t key)
	{
		if (key == 0) return dd_view_u8{};
		auto& reg = icons_registry();
		AcquireSRWLockShared(&reg.lock);
		dd_view_u8 found{};
		for (const auto& entry : reg.entries)
		{
			if (entry.key == key)
			{
				found = entry.bytes;
				break;
			}
		}
		ReleaseSRWLockShared(&reg.lock);
		return found;
	}

	IDWriteFontFileLoader* icon_font_file_loader_pointer();

	// The icon font's bytes, read in place. DirectWrite holds a stream while a face opened from it lives, so the
	// streams come from a fixed pool: a slot is claimed atomically (0 -> 1) and cleared before release (1 -> 0).
	class icon_font_stream final : public IDWriteFontFileStream
	{
	public:
		icon_font_stream() = default;
		icon_font_stream(const icon_font_stream&) = delete;
		icon_font_stream& operator=(const icon_font_stream&) = delete;
		virtual ~icon_font_stream() = default;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileStream))
			{
				*object = static_cast<IDWriteFontFileStream*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }

		ULONG STDMETHODCALLTYPE Release() override
		{
			ULONG current = refs_.load(std::memory_order_relaxed);
			for (;;)
			{
				if (current == 0) return 0;
				if (current == 1)
				{
					std::atomic_thread_fence(std::memory_order_acquire);
					bytes_ = dd_view_u8{};
					refs_.store(0, std::memory_order_release);
					return 0;
				}
				if (refs_.compare_exchange_weak(current, current - 1, std::memory_order_release,
				                                std::memory_order_relaxed))
					return current - 1;
			}
		}

		HRESULT STDMETHODCALLTYPE ReadFileFragment(const void** fragment_start, UINT64 file_offset,
		                                           UINT64 fragment_size, void** fragment_context) override
		{
			const auto size = static_cast<UINT64>(bytes_.len);
			if (bytes_.p != nullptr && file_offset <= size && fragment_size <= size &&
			    file_offset <= size - fragment_size)
			{
				*fragment_start = bytes_.p + static_cast<size_t>(file_offset);
				*fragment_context = nullptr;
				return S_OK;
			}
			*fragment_start = nullptr;
			*fragment_context = nullptr;
			return E_FAIL;
		}

		void STDMETHODCALLTYPE ReleaseFileFragment(void*) override {}

		HRESULT STDMETHODCALLTYPE GetFileSize(UINT64* file_size) override
		{
			*file_size = static_cast<UINT64>(bytes_.len);
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64* last_write_time) override
		{
			// The concept of a write time does not apply to memory.
			*last_write_time = 0;
			return E_NOTIMPL;
		}

		bool try_claim(const dd_view_u8 bytes)
		{
			ULONG expected = 0;
			if (!refs_.compare_exchange_strong(expected, 1, std::memory_order_acquire, std::memory_order_relaxed))
				return false;
			bytes_ = bytes;
			return true;
		}

	private:
		std::atomic<ULONG> refs_{0};
		dd_view_u8 bytes_{};
	};

	// The file enumerator of the icon font's collection: one file, keyed by the registration key. A slot is claimed
	// atomically (0 -> 1) and cleared before its count returns to zero, so nothing it held outlives the enumeration.
	class icon_font_file_enumerator final : public IDWriteFontFileEnumerator
	{
	public:
		icon_font_file_enumerator() = default;
		icon_font_file_enumerator(const icon_font_file_enumerator&) = delete;
		icon_font_file_enumerator& operator=(const icon_font_file_enumerator&) = delete;
		virtual ~icon_font_file_enumerator() = default;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileEnumerator))
			{
				*object = static_cast<IDWriteFontFileEnumerator*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }

		ULONG STDMETHODCALLTYPE Release() override
		{
			ULONG current = refs_.load(std::memory_order_relaxed);
			for (;;)
			{
				if (current == 0) return 0;
				if (current == 1)
				{
					std::atomic_thread_fence(std::memory_order_acquire);
					current_.Reset();
					factory_ = nullptr;
					key_ = 0;
					index_ = 0;
					refs_.store(0, std::memory_order_release);
					return 0;
				}
				if (refs_.compare_exchange_weak(current, current - 1, std::memory_order_release,
				                                std::memory_order_relaxed))
					return current - 1;
			}
		}

		HRESULT STDMETHODCALLTYPE MoveNext(BOOL* has_current) override
		{
			if (has_current != nullptr) *has_current = FALSE;
			current_.Reset();

			HRESULT result = S_FALSE;
			if (index_ == 0 && factory_ != nullptr && key_ != 0)
			{
				ComPtr<IDWriteFontFile> file;
				if (SUCCEEDED(factory_->CreateCustomFontFileReference(&key_, sizeof(key_),
				                                                      icon_font_file_loader_pointer(), &file)))
				{
					current_ = file;
					result = S_OK;
				}
			}

			if (has_current != nullptr) *has_current = result == S_OK;
			++index_;
			return result;
		}

		HRESULT STDMETHODCALLTYPE GetCurrentFontFile(IDWriteFontFile** file) override
		{
			*file = current_.Get();
			if (*file != nullptr) (*file)->AddRef();
			return S_OK;
		}

		bool try_claim(IDWriteFactory* const factory, const uint32_t key)
		{
			ULONG expected = 0;
			if (!refs_.compare_exchange_strong(expected, 1, std::memory_order_acquire, std::memory_order_relaxed))
				return false;
			factory_ = factory;
			key_ = key;
			index_ = 0;
			current_.Reset();
			return true;
		}

	private:
		std::atomic<ULONG> refs_{0};
		IDWriteFactory* factory_ = nullptr;
		uint32_t key_ = 0;
		int index_ = 0;
		ComPtr<IDWriteFontFile> current_;
	};

	std::array<icon_font_stream, icon_stream_slots>& icon_streams()
	{
		static std::array<icon_font_stream, icon_stream_slots> streams;
		return streams;
	}

	std::array<icon_font_file_enumerator, icon_enumerator_slots>& icon_enumerators()
	{
		static std::array<icon_font_file_enumerator, icon_enumerator_slots> enumerators;
		return enumerators;
	}

	// A stream on the icon font's bytes, its first reference taken; null when every slot is in use.
	icon_font_stream* acquire_icon_stream(const dd_view_u8 bytes)
	{
		for (auto& stream : icon_streams())
		{
			if (stream.try_claim(bytes)) return &stream;
		}
		return nullptr;
	}

	icon_font_file_enumerator* acquire_icon_enumerator(IDWriteFactory* const factory, const uint32_t key)
	{
		for (auto& enumerator : icon_enumerators())
		{
			if (enumerator.try_claim(factory, key)) return &enumerator;
		}
		return nullptr;
	}

	// Immortal: DirectWrite holds it for as long as a font from it lives, so it is never freed.
	class icon_font_file_loader final : public IDWriteFontFileLoader
	{
	public:
		icon_font_file_loader() = default;
		icon_font_file_loader(const icon_font_file_loader&) = delete;
		icon_font_file_loader& operator=(const icon_font_file_loader&) = delete;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileLoader))
			{
				*object = static_cast<IDWriteFontFileLoader*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }

		ULONG STDMETHODCALLTYPE Release() override { return --refs_; }

		HRESULT STDMETHODCALLTYPE CreateStreamFromKey(const void* key, UINT32 key_size,
		                                              IDWriteFontFileStream** stream) override
		{
			*stream = nullptr;
			if (key == nullptr || key_size != sizeof(uint32_t)) return E_INVALIDARG;

			uint32_t icon_key = 0;
			std::memcpy(&icon_key, key, sizeof(icon_key));
			const auto bytes = lookup_icon_bytes(icon_key);
			if (bytes.p == nullptr || bytes.len == 0) return E_FAIL;

			icon_font_stream* const opened = acquire_icon_stream(bytes);
			if (opened == nullptr) return E_OUTOFMEMORY;
			*stream = opened;
			return S_OK;
		}

	private:
		std::atomic<ULONG> refs_{0};
	};

	// Immortal, as the file loader is.
	class icon_font_collection_loader final : public IDWriteFontCollectionLoader
	{
	public:
		icon_font_collection_loader() = default;
		icon_font_collection_loader(const icon_font_collection_loader&) = delete;
		icon_font_collection_loader& operator=(const icon_font_collection_loader&) = delete;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontCollectionLoader))
			{
				*object = static_cast<IDWriteFontCollectionLoader*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }

		ULONG STDMETHODCALLTYPE Release() override { return --refs_; }

		HRESULT STDMETHODCALLTYPE CreateEnumeratorFromKey(IDWriteFactory* factory, const void* key, UINT32 key_size,
		                                                  IDWriteFontFileEnumerator** enumerator) override
		{
			*enumerator = nullptr;
			if (key == nullptr || key_size != sizeof(uint32_t)) return E_INVALIDARG;
			uint32_t icon_key = 0;
			std::memcpy(&icon_key, key, sizeof(icon_key));
			icon_font_file_enumerator* const opened = acquire_icon_enumerator(factory, icon_key);
			if (opened == nullptr) return E_OUTOFMEMORY;
			*enumerator = opened;
			return S_OK;
		}

	private:
		std::atomic<ULONG> refs_{0};
	};

	icon_font_file_loader& icon_font_file_loader_instance()
	{
		static icon_font_file_loader loader;
		return loader;
	}

	IDWriteFontFileLoader* icon_font_file_loader_pointer()
	{
		return &icon_font_file_loader_instance();
	}

	icon_font_collection_loader& icon_font_collection_loader_instance()
	{
		static icon_font_collection_loader loader;
		return loader;
	}

	// Registers the icon font's loaders with the factory. A loader already registered is the expected answer to a
	// second host, so it is not a failure.
	dd_status register_icon_loaders(IDWriteFactory* const factory)
	{
		const auto file = factory->RegisterFontFileLoader(&icon_font_file_loader_instance());
		if (FAILED(file) && file != DWRITE_E_ALREADYREGISTERED) return DD_UNSUPPORTED;
		const auto collection = factory->RegisterFontCollectionLoader(&icon_font_collection_loader_instance());
		if (FAILED(collection) && collection != DWRITE_E_ALREADYREGISTERED) return DD_UNSUPPORTED;
		return DD_OK;
	}

	// A handle's entry. A primary is a face open_face made; a fallback is a face a glyph run drew in, whose line box is
	// its primary's. Its strings take the host's names memory, so the entry is moved, never copied.
	struct face_entry
	{
		explicit face_entry(std::pmr::memory_resource* const mr) : request_family(mr), fingerprint(mr), name(mr) {}
		face_entry(const face_entry&) = delete;
		face_entry& operator=(const face_entry&) = delete;
		face_entry(face_entry&&) noexcept = default;

		bool primary = false;

		// The request a primary was made from, and the icon generation it resolved under: the same request finds the
		// same handle until the icon font changes.
		pmr_string request_family;
		float request_size = 0.0f;
		int32_t request_weight = 0;
		bool request_italic = false;
		bool request_cell_size = false;
		bool request_exact_size = false;
		uint32_t request_generation = 0;

		ComPtr<IDWriteFontFace> face;
		pmr_string fingerprint;
		float em = 0.0f;
		uint32_t line_source = 0;      // the primary whose line box this entry uses; its own, for a primary
		int font_size = 0;             // that primary's em, rounded up: the size its line box is measured at
		DWRITE_FONT_METRICS metrics{}; // that primary's metrics

		// A primary's layout attributes, which a layout sets over the ranges of its other spans.
		ComPtr<IDWriteFontCollection> collection;
		ComPtr<IDWriteTextFormat> format;
		pmr_wstring name;
		int32_t weight = 400;
		bool italic = false;
	};

	int32_t line_height_of(const face_entry& e)
	{
		const auto& m = e.metrics;
		if (m.designUnitsPerEm == 0) return e.font_size;
		return mul_div_round(m.ascent + m.descent + m.lineGap, e.font_size, m.designUnitsPerEm);
	}

	// The distance from the baseline up to the top a glyph's box is placed at: the ascent and the line gap.
	// render_glyph cuts the raster at the ascent alone, so this is not the raster's own top edge.
	int32_t baseline_of(const face_entry& e)
	{
		const auto& m = e.metrics;
		if (m.designUnitsPerEm == 0) return e.font_size;
		return mul_div_round(m.ascent + m.lineGap, e.font_size, m.designUnitsPerEm);
	}

	struct span16
	{
		uint32_t begin;
		uint32_t end;
		uint32_t primary;
	};

	struct pending_glyph
	{
		draw_glyph glyph;
		uint32_t line;
	};

	class dwrite_host
	{
	public:
		dwrite_host(void* const names, const size_t names_size, void* const scratch, const size_t scratch_size) :
			names_(names, names_size, std::pmr::null_memory_resource()),
			faces_(std::pmr::polymorphic_allocator<face_entry>(&names_)), scratch_(scratch), scratch_size_(scratch_size)
		{
			faces_.reserve(max_faces);
		}
		dwrite_host(const dwrite_host&) = delete;
		dwrite_host& operator=(const dwrite_host&) = delete;

		ComPtr<IDWriteFactory> factory;
		ComPtr<IDWriteTextAnalyzer> analyzer;
		ComPtr<IDWriteFontCollection> system_fonts;
		uint32_t icon_generation =
			0; // advances when the icon font changes, so a request after the change resolves anew

		draw_face open_face(const draw_face_desc* desc);
		dd_status face_metrics(draw_face face, draw_face_metrics* out) const;
		dd_status layout(const draw_text_request& request, draw_layout_out& out);
		dd_status breaks(dd_string text, dd_slice_u32 out, size_t* count);
		dd_status glyph(draw_face face, uint32_t index, draw_glyph_raster& out);
		dd_status installed_family(dd_string name, dd_slice_u8 out, size_t* len) const;
		dd_status generic_family(dd_string generic, dd_slice_u8 out, size_t* len) const;
		dd_status icon_font(dd_view_u8 bytes, dd_string family);

		// The handle of the fallback face for a glyph run's face at an em, drawn under a primary's line box.
		uint32_t find_glyph_face_by_ptr(IDWriteFontFace* face, float em, uint32_t line_source) const;
		uint32_t glyph_face(IDWriteFontFace* face, const pmr_string& fingerprint, float em, uint32_t line_source);
		uint32_t primary_of(uint32_t face) const;

	private:
		uint32_t add_face(face_entry&& entry);
		bool make_primary(IDWriteFontCollection* collection, const pmr_wstring& name, float size, int32_t weight,
		                  bool italic, bool cell_size, bool exact_size, face_entry& out);
		ComPtr<IDWriteFontCollection> icon_collection();
		pmr_string system_family(std::wstring_view name, std::pmr::memory_resource* mr) const;

		std::pmr::monotonic_buffer_resource names_; // what lasts the host's life: its faces and their names
		pmr_vector<face_entry> faces_;              // a handle is an index plus one; zero is none
		uint32_t icon_key_ = 0;                     // monotonic key of this host's registered icon font, or 0
		void* scratch_;
		size_t scratch_size_;
	};

	// Receives the glyphs DirectWrite draws, in place of a screen. A COM callback must not throw, so a failure is kept
	// here and the layout reports it.
	class glyph_collector final : public IDWriteTextRenderer
	{
	public:
		glyph_collector(dwrite_host& host, const text_units& text, const pmr_vector<span16>& spans,
		                const pmr_vector<uint32_t>& line_starts, pmr_vector<pending_glyph>& glyphs,
		                std::pmr::memory_resource* const mr) :
			host_(host), text_(text), spans_(spans), line_starts_(line_starts), glyphs_(glyphs), mr_(mr)
		{
		}
		glyph_collector(const glyph_collector&) = delete;
		glyph_collector& operator=(const glyph_collector&) = delete;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) ||
			    riid == __uuidof(IDWriteTextRenderer))
			{
				*object = static_cast<IDWriteTextRenderer*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		// Stack-owned: the count only balances the calls DirectWrite makes, and nothing is freed.
		ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }

		ULONG STDMETHODCALLTYPE Release() override { return --refs_; }

		HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override
		{
			*disabled = FALSE;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override
		{
			*transform = DWRITE_MATRIX{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixels_per_dip) override
		{
			*pixels_per_dip = 1.0f;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, const FLOAT baseline_x, const FLOAT baseline_y,
		                                       DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run,
		                                       const DWRITE_GLYPH_RUN_DESCRIPTION* description, IUnknown*) override
		{
			if (status_ != DD_OK) return E_FAIL;
			try
			{
				place_run(baseline_x, baseline_y, run, description);
				return S_OK;
			}
			catch (...)
			{
				status_ = exception_status();
				return E_FAIL;
			}
		}

		HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override
		{
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*,
		                                            IUnknown*) override
		{
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
		                                           IUnknown*) override
		{
			return S_OK;
		}

		dd_status status() const { return status_; }

	private:
		void place_run(const FLOAT baseline_x, const FLOAT baseline_y, const DWRITE_GLYPH_RUN* const run,
		               const DWRITE_GLYPH_RUN_DESCRIPTION* const description)
		{
			if (run == nullptr || run->glyphCount == 0) return;

			const uint32_t count = run->glyphCount;
			const uint32_t position = description != nullptr ? description->textPosition : 0;
			const uint32_t length = description != nullptr ? description->stringLength : 0;
			const uint16_t* const clusters = description != nullptr ? description->clusterMap : nullptr;

			// A glyph's cluster is the first character mapped to it, as text_cluster_spans_for_glyph_run finds it; a
			// glyph no character maps to belongs to the cluster before it.
			pmr_vector<uint32_t> cluster(static_cast<size_t>(count), UINT32_MAX, mr_);
			if (clusters != nullptr)
			{
				for (uint32_t c = 0; c < length; ++c)
				{
					const uint32_t mapped = clusters[c];
					if (mapped < count && cluster[mapped] == UINT32_MAX) cluster[mapped] = position + c;
				}
			}
			uint32_t previous = position;
			for (auto& at : cluster)
			{
				if (at == UINT32_MAX) at = previous;
				else previous = at;
			}

			// The placement: the baseline on a whole pixel, and a right-to-left run's glyphs laid back from the origin.
			const float top = std::floor(baseline_y + 0.5f);
			const bool left_to_right = (run->bidiLevel & 0x01) == 0;
			pmr_string fingerprint(mr_);
			bool has_fingerprint = false;
			pmr_vector<std::pair<uint32_t, uint32_t>> handles(mr_); // line source to face, within this run
			float pen = 0.0f;

			for (uint32_t i = 0; i < count; ++i)
			{
				const float advance = run->glyphAdvances[i];
				float along = pen;
				float ascender = 0.0f;
				if (run->glyphOffsets != nullptr)
				{
					along += run->glyphOffsets[i].advanceOffset;
					ascender = run->glyphOffsets[i].ascenderOffset;
				}

				const uint32_t source = primary_for(cluster[i]);
				uint32_t face = 0;
				for (const auto& [line_source, handle] : handles)
				{
					if (line_source == source)
					{
						face = handle;
						break;
					}
				}
				if (face == 0)
				{
					if (run->fontFace == nullptr)
					{
						face = source;
					}
					else
					{
						face = host_.find_glyph_face_by_ptr(run->fontFace, run->fontEmSize, source);
						if (face == 0)
						{
							if (!has_fingerprint)
							{
								fingerprint = font_fingerprint(run->fontFace, mr_);
								has_fingerprint = true;
							}
							face = host_.glyph_face(run->fontFace, fingerprint, run->fontEmSize, source);
						}
					}
					handles.emplace_back(source, face);
				}

				pending_glyph placed{};
				placed.glyph.face = face;
				placed.glyph.glyph = run->glyphIndices[i];
				placed.glyph.cluster = text_.to8[std::min<size_t>(cluster[i], text_.to8.size() - 1)];
				placed.glyph.x = left_to_right ? baseline_x + along : baseline_x - along - advance;
				placed.glyph.y = top - ascender;
				placed.glyph.advance = advance;
				placed.line = line_of(cluster[i]);
				glyphs_.push_back(placed);
				pen += advance;
			}
		}

		// The primary whose span holds a UTF-16 index.
		uint32_t primary_for(const uint32_t at) const
		{
			const auto found = std::upper_bound(spans_.begin(), spans_.end(), at,
			                                    [](const uint32_t value, const span16& s) { return value < s.begin; });
			return found == spans_.begin() ? spans_.front().primary : std::prev(found)->primary;
		}

		// The line that holds a UTF-16 index.
		uint32_t line_of(const uint32_t at) const
		{
			const auto found = std::upper_bound(line_starts_.begin(), line_starts_.end(), at);
			return found == line_starts_.begin()
			           ? 0u
			           : static_cast<uint32_t>(std::distance(line_starts_.begin(), found) - 1);
		}

		dwrite_host& host_;
		const text_units& text_;
		const pmr_vector<span16>& spans_;
		const pmr_vector<uint32_t>& line_starts_;
		pmr_vector<pending_glyph>& glyphs_;
		std::pmr::memory_resource* mr_;
		dd_status status_ = DD_OK;
		std::atomic<ULONG> refs_{1};
	};

	// The text a line-break analysis reads: the whole text, from any position.
	class break_source final : public IDWriteTextAnalysisSource
	{
	public:
		explicit break_source(const pmr_wstring& text) : text_(text) {}
		break_source(const break_source&) = delete;
		break_source& operator=(const break_source&) = delete;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteTextAnalysisSource))
			{
				*object = static_cast<IDWriteTextAnalysisSource*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }

		ULONG STDMETHODCALLTYPE Release() override { return --refs_; }

		HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 position, const WCHAR** text, UINT32* length) override
		{
			const auto total = static_cast<UINT32>(text_.size());
			*text = position < total ? text_.c_str() + position : nullptr;
			*length = position < total ? total - position : 0;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 position, const WCHAR** text, UINT32* length) override
		{
			const auto total = static_cast<UINT32>(text_.size());
			*text = position > 0 && position <= total ? text_.c_str() : nullptr;
			*length = *text != nullptr ? position : 0;
			return S_OK;
		}

		DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override
		{
			return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
		}

		HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 position, UINT32* length, const WCHAR** locale) override
		{
			const auto total = static_cast<UINT32>(text_.size());
			*locale = L"";
			*length = position < total ? total - position : 0;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32 position, UINT32* length,
		                                                IDWriteNumberSubstitution** substitution) override
		{
			const auto total = static_cast<UINT32>(text_.size());
			*substitution = nullptr;
			*length = position < total ? total - position : 0;
			return S_OK;
		}

	private:
		std::atomic<ULONG> refs_{1};
		const pmr_wstring& text_;
	};

	// Takes the line-break conditions the analyser reports for each UTF-16 unit.
	class break_sink final : public IDWriteTextAnalysisSink
	{
	public:
		explicit break_sink(pmr_vector<DWRITE_LINE_BREAKPOINT>& breakpoints) : breakpoints_(breakpoints) {}
		break_sink(const break_sink&) = delete;
		break_sink& operator=(const break_sink&) = delete;

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
		{
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteTextAnalysisSink))
			{
				*object = static_cast<IDWriteTextAnalysisSink*>(this);
				AddRef();
				return S_OK;
			}
			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }

		ULONG STDMETHODCALLTYPE Release() override { return --refs_; }

		HRESULT STDMETHODCALLTYPE SetScriptAnalysis(UINT32, UINT32, const DWRITE_SCRIPT_ANALYSIS*) override
		{
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetLineBreakpoints(UINT32 position, UINT32 length,
		                                             const DWRITE_LINE_BREAKPOINT* breakpoints) override
		{
			for (UINT32 k = 0; k < length; ++k)
			{
				const auto at = static_cast<size_t>(position) + k;
				if (at < breakpoints_.size()) breakpoints_[at] = breakpoints[k];
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetBidiLevel(UINT32, UINT32, UINT8, UINT8) override { return S_OK; }

		HRESULT STDMETHODCALLTYPE SetNumberSubstitution(UINT32, UINT32, IDWriteNumberSubstitution*) override
		{
			return S_OK;
		}

	private:
		std::atomic<ULONG> refs_{1};
		pmr_vector<DWRITE_LINE_BREAKPOINT>& breakpoints_;
	};

	bool spans_cover(const draw_text_span_view spans, const size_t len)
	{
		if (spans.len == 0 || spans.p == nullptr) return false;
		size_t at = 0;
		for (size_t k = 0; k < spans.len; ++k)
		{
			const auto& s = spans.p[k];
			if (static_cast<size_t>(s.begin) != at || s.end < s.begin) return false;
			at = s.end;
		}
		return at == len;
	}

	DWRITE_TEXT_ALIGNMENT alignment_of(const draw_text_align align)
	{
		switch (align)
		{
		case DRAW_ALIGN_CENTRE: return DWRITE_TEXT_ALIGNMENT_CENTER;
		case DRAW_ALIGN_RIGHT: return DWRITE_TEXT_ALIGNMENT_TRAILING;
		case DRAW_ALIGN_LEFT: return DWRITE_TEXT_ALIGNMENT_LEADING;
		}
		return DWRITE_TEXT_ALIGNMENT_LEADING;
	}

	// The width a layout measures: its text with the whitespace that ends it, but no wider than the box a wrapping
	// layout is given, past which the whitespace at each break hangs.
	int measured_width(IDWriteTextLayout* const layout, const DWRITE_TEXT_METRICS& m)
	{
		auto width = m.widthIncludingTrailingWhitespace;
		if (layout->GetWordWrapping() != DWRITE_WORD_WRAPPING_NO_WRAP)
			width = std::min(width, std::max(m.width, m.layoutWidth));
		return round_up_float(width);
	}

	// The generic families a CSS name stands for, with the faces Windows installs for each kind, in preference order.
	struct generic_row
	{
		const char* kind;
		const wchar_t* faces[3];
	};

	constexpr generic_row generic_rows[] = {
		{"serif", {L"Times New Roman", L"Georgia", L"Cambria"}},
		{"sans-serif", {L"Arial", L"Segoe UI", L"Tahoma"}},
		{"monospace", {L"Consolas", L"Courier New", L"Lucida Console"}},
		{"cursive", {L"Comic Sans MS", L"Segoe Script", L"Segoe Print"}},
		{"fantasy", {L"Impact", L"Gabriola", L"Arial Black"}},
		{"system-ui", {L"Segoe UI", L"Tahoma", L"Arial"}},
		{"emoji", {L"Segoe UI Emoji", L"Segoe UI Symbol", L"Arial"}},
		{"math", {L"Cambria Math", L"Segoe UI Symbol", L"Times New Roman"}},
	};

	dwrite_host& host_of(void* const ctx)
	{
		LD_CHECK(ctx != nullptr);
		return *static_cast<dwrite_host*>(ctx);
	}

	draw_face dwrite_host::open_face(const draw_face_desc* const desc)
	{
		if (desc == nullptr) return 0;

		const std::string_view requested = utf8_view(desc->family);
		for (size_t k = 0; k < faces_.size(); ++k)
		{
			const auto& e = faces_[k];
			if (e.primary && std::string_view(e.request_family) == requested && e.request_size == desc->size &&
			    e.request_weight == desc->weight && e.request_italic == desc->italic &&
			    e.request_cell_size == desc->cell_size && e.request_exact_size == desc->exact_size &&
			    e.request_generation == icon_generation)
				return static_cast<draw_face>(k + 1);
		}

		if (faces_.size() >= max_faces) return 0;

		// The family's search: the icon collection, then the system's family, then the Segoe MDL2 retry, then Arial and
		// Tahoma.
		call_memory scratch(scratch_, scratch_size_);
		std::pmr::memory_resource* const mr = scratch.get();
		const std::string_view family = requested.empty() ? std::string_view("Calibri") : requested;
		const auto name = wide_of(string_of_view(family), mr);
		const float size = std::max(1.0f, desc->size);
		face_entry entry(&names_);
		bool made = false;
		if (icon_key_ != 0)
		{
			const auto icons = icon_collection();
			made = icons.Get() != nullptr && make_primary(icons.Get(), name, size, desc->weight, desc->italic,
			                                              desc->cell_size, desc->exact_size, entry);
		}
		if (!made)
		{
			made = make_primary(system_fonts.Get(), name, size, desc->weight, desc->italic, desc->cell_size,
			                    desc->exact_size, entry);
		}
		if (!made && family == "Segoe Fluent Icons")
		{
			const pmr_wstring mdl2(L"Segoe MDL2 Assets", mr);
			made = make_primary(system_fonts.Get(), mdl2, size, desc->weight, desc->italic, desc->cell_size,
			                    desc->exact_size, entry);
		}
		if (!made)
		{
			const pmr_wstring arial(L"Arial", mr);
			made = make_primary(system_fonts.Get(), arial, size, desc->weight, desc->italic, desc->cell_size,
			                    desc->exact_size, entry);
		}
		if (!made)
		{
			const pmr_wstring tahoma(L"Tahoma", mr);
			made = make_primary(system_fonts.Get(), tahoma, size, desc->weight, desc->italic, desc->cell_size,
			                    desc->exact_size, entry);
		}
		if (!made) return 0;

		entry.primary = true;
		entry.request_family.assign(requested);
		entry.request_size = desc->size;
		entry.request_weight = desc->weight;
		entry.request_italic = desc->italic;
		entry.request_cell_size = desc->cell_size;
		entry.request_exact_size = desc->exact_size;
		entry.request_generation = icon_generation;
		const uint32_t handle = add_face(std::move(entry));
		faces_[handle - 1].line_source = handle;
		return handle;
	}

	bool dwrite_host::make_primary(IDWriteFontCollection* const collection, const pmr_wstring& name, const float size,
	                               const int32_t weight, const bool italic, const bool cell_size, const bool exact_size,
	                               face_entry& out)
	{
		UINT32 index = 0;
		BOOL exists = FALSE;
		if (collection == nullptr || FAILED(collection->FindFamilyName(name.c_str(), &index, &exists)) || !exists)
			return false;

		ComPtr<IDWriteFontFamily> family;
		ComPtr<IDWriteFont> font;
		ComPtr<IDWriteFontFace> face;
		const auto dw_weight = static_cast<DWRITE_FONT_WEIGHT>(std::clamp(weight, 100, 900));
		const auto dw_style = italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
		if (FAILED(collection->GetFontFamily(index, &family)) ||
		    FAILED(family->GetFirstMatchingFont(dw_weight, DWRITE_FONT_STRETCH_NORMAL, dw_style, &font)) ||
		    FAILED(font->CreateFontFace(&face)))
			return false;

		float actual = size;
		if (cell_size)
		{
			DWRITE_FONT_METRICS metrics{};
			face->GetMetrics(&metrics);
			const auto cell = metrics.ascent + metrics.descent + metrics.lineGap;
			if (cell > 0 && metrics.designUnitsPerEm > 0)
			{
				// mul_div_round's rounding, in double, so a whole size gives its em exactly.
				const auto rounded = std::floor(
					static_cast<double>(size) * metrics.designUnitsPerEm / static_cast<double>(cell) + 0.5);
				actual = std::max(1.0f, static_cast<float>(rounded));
			}
		}

		const auto em = exact_size ? actual : whole_pixel_size(face.Get(), actual);
		ComPtr<IDWriteTextFormat> format;
		if (FAILED(factory->CreateTextFormat(name.c_str(), collection, dw_weight, dw_style, DWRITE_FONT_STRETCH_NORMAL,
		                                     em, L"", &format)) ||
		    format.Get() == nullptr)
			return false;

		out.face = face;
		out.fingerprint = font_fingerprint(face.Get(), &names_);
		out.em = em;
		out.font_size = static_cast<int>(std::ceil(em));
		face->GetMetrics(&out.metrics);
		out.collection = collection;
		out.format = format;
		out.name = name;
		out.weight = static_cast<int32_t>(dw_weight);
		out.italic = italic;
		return true;
	}

	ComPtr<IDWriteFontCollection> dwrite_host::icon_collection()
	{
		ComPtr<IDWriteFontCollection> collection;
		if (icon_key_ == 0) return collection;
		if (FAILED(factory->CreateCustomFontCollection(&icon_font_collection_loader_instance(), &icon_key_,
		                                               sizeof(icon_key_), &collection)))
			collection.Reset();
		return collection;
	}

	dd_status dwrite_host::face_metrics(const draw_face face, draw_face_metrics* const out) const
	{
		if (face == 0 || face > faces_.size()) return DD_INVALID_ARGUMENT;
		const auto& entry = faces_[face - 1];
		out->line_height = line_height_of(entry);
		out->baseline = baseline_of(entry);
		return DD_OK;
	}

	uint32_t dwrite_host::primary_of(const uint32_t face) const
	{
		return face == 0 || face > faces_.size() ? 0 : faces_[face - 1].line_source;
	}

	uint32_t dwrite_host::add_face(face_entry&& entry)
	{
		if (faces_.size() >= max_faces) throw face_limit_error{};
		faces_.push_back(std::move(entry));
		return static_cast<uint32_t>(faces_.size());
	}

	uint32_t dwrite_host::find_glyph_face_by_ptr(IDWriteFontFace* const face, const float em,
	                                             const uint32_t line_source) const
	{
		for (size_t k = 0; k < faces_.size(); ++k)
		{
			const auto& e = faces_[k];
			if (e.line_source == line_source && e.em == em && e.face.Get() == face) return static_cast<uint32_t>(k + 1);
		}
		return 0;
	}

	uint32_t dwrite_host::glyph_face(IDWriteFontFace* const face, const pmr_string& fingerprint, const float em,
	                                 const uint32_t line_source)
	{
		for (size_t k = 0; k < faces_.size(); ++k)
		{
			const auto& e = faces_[k];
			if (e.line_source == line_source && e.em == em && (e.face.Get() == face || e.fingerprint == fingerprint))
				return static_cast<uint32_t>(k + 1);
		}

		const auto& source = faces_[line_source - 1];
		face_entry entry(&names_);
		entry.face = face;
		entry.fingerprint = fingerprint;
		entry.em = em;
		entry.line_source = line_source;
		entry.font_size = source.font_size;
		entry.metrics = source.metrics;
		return add_face(std::move(entry));
	}

	pmr_string dwrite_host::system_family(const std::wstring_view name, std::pmr::memory_resource* const mr) const
	{
		pmr_string found(mr);
		if (name.empty() || system_fonts.Get() == nullptr) return found;

		const pmr_wstring wide(name.data(), name.size(), mr);
		UINT32 index = 0;
		BOOL exists = FALSE;
		if (FAILED(system_fonts->FindFamilyName(wide.c_str(), &index, &exists)) || !exists) return found;

		// The family's name as the system spells it, in English where it has one.
		ComPtr<IDWriteFontFamily> family;
		ComPtr<IDWriteLocalizedStrings> names;
		if (FAILED(system_fonts->GetFontFamily(index, &family)) || FAILED(family->GetFamilyNames(&names)) ||
		    names.Get() == nullptr || names->GetCount() == 0)
		{
			append_utf8_of_utf16(found, wide);
			return found;
		}

		UINT32 spelled = 0;
		BOOL has_locale = FALSE;
		if (FAILED(names->FindLocaleName(L"en-us", &spelled, &has_locale)) || !has_locale) spelled = 0;

		UINT32 length = 0;
		if (FAILED(names->GetStringLength(spelled, &length)))
		{
			append_utf8_of_utf16(found, wide);
			return found;
		}
		pmr_wstring text(static_cast<size_t>(length) + 1, L'\0', mr);
		if (FAILED(names->GetString(spelled, text.data(), length + 1)))
		{
			append_utf8_of_utf16(found, wide);
			return found;
		}
		text.resize(length);
		append_utf8_of_utf16(found, text);
		return found;
	}

	dd_status dwrite_host::installed_family(const dd_string name, const dd_slice_u8 out, size_t* const len) const
	{
		call_memory scratch(scratch_, scratch_size_);
		std::pmr::memory_resource* const mr = scratch.get();
		return write_text(system_family(wide_of(name, mr), mr), out, len);
	}

	dd_status dwrite_host::generic_family(const dd_string generic, const dd_slice_u8 out, size_t* const len) const
	{
		call_memory scratch(scratch_, scratch_size_);
		std::pmr::memory_resource* const mr = scratch.get();
		pmr_string found(mr);
		if (equals(generic, "system-ui"))
		{
			// The system's own interface face comes first: on a Japanese system it is Yu Gothic UI, not Segoe UI.
			NONCLIENTMETRICSW metrics{};
			metrics.cbSize = static_cast<UINT>(sizeof(metrics));
			if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, metrics.cbSize, &metrics, 0))
			{
				const auto* const face_name = metrics.lfMessageFont.lfFaceName;
				found = system_family(std::wstring_view(face_name, wcsnlen(face_name, LF_FACESIZE)), mr);
			}
		}

		for (const auto& row : generic_rows)
		{
			if (!found.empty()) break;
			if (!equals(generic, row.kind)) continue;
			for (const wchar_t* const face : row.faces)
			{
				found = system_family(face, mr);
				if (!found.empty()) break;
			}
		}
		return write_text(found, out, len);
	}

	dd_status dwrite_host::icon_font(const dd_view_u8 bytes, const dd_string family)
	{
		if (bytes.len != 0)
		{
			if (bytes.p == nullptr) return DD_INVALID_ARGUMENT;
			icon_key_ = register_icon_bytes(bytes);
			++icon_generation;
			return DD_OK;
		}

		if (family.len == 0) return DD_INVALID_ARGUMENT;
		call_memory scratch(scratch_, scratch_size_);
		std::pmr::memory_resource* const mr = scratch.get();
		pmr_wstring name = wide_of(family, mr);
		if (system_family(name, mr).empty() && name == L"Segoe Fluent Icons") name = L"Segoe MDL2 Assets";
		if (system_family(name, mr).empty()) return DD_NOT_FOUND;

		// The installed family takes the icon indices, so the bundled font is no longer the one drawn.
		icon_key_ = 0;
		++icon_generation;
		return DD_OK;
	}

	dd_status dwrite_host::glyph(const draw_face face, const uint32_t index, draw_glyph_raster& out)
	{
		if (face == 0 || face > faces_.size()) return DD_INVALID_ARGUMENT;
		const auto& entry = faces_[face - 1];

		// The box's left and top, and the format, are set for every glyph; a glyph that draws nothing has no box.
		out.left = -glyph_spacing;
		out.top = baseline_of(entry);
		out.width = 0;
		out.height = 0;
		out.format = DRAW_GLYPH_COVERAGE;

		// Glyph 0, the missing glyph, is never drawn, so it has no raster.
		if (index == 0 || index > 0xFFFF || entry.metrics.designUnitsPerEm == 0) return DD_OK;
		const auto index16 = static_cast<UINT16>(index);
		DWRITE_GLYPH_METRICS glyph_metrics{};
		if (FAILED(entry.face->GetDesignGlyphMetrics(&index16, 1, &glyph_metrics))) return DD_OK;

		// The raster is measured at the line box's ascent, as render_glyph measures it, and cut at the line's height.
		const auto& m = entry.metrics;
		const auto line_height = mul_div_round(m.ascent + m.descent + m.lineGap, entry.font_size, m.designUnitsPerEm);
		const auto base_render = mul_div_round(m.ascent, entry.font_size, m.designUnitsPerEm);

		const float no_advance = 0.0f;
		const DWRITE_GLYPH_OFFSET no_offset{};
		DWRITE_GLYPH_RUN run{};
		run.fontFace = entry.face.Get();
		run.fontEmSize = entry.em;
		run.glyphCount = 1;
		run.glyphIndices = &index16;
		run.glyphAdvances = &no_advance;
		run.glyphOffsets = &no_offset;
		run.isSideways = FALSE;
		run.bidiLevel = 0;

		ComPtr<IDWriteGlyphRunAnalysis> analysis;
		if (FAILED(factory->CreateGlyphRunAnalysis(&run, 1.0f, nullptr, DWRITE_RENDERING_MODE_NATURAL,
		                                           DWRITE_MEASURING_MODE_NATURAL, 0.0f, 0.0f, &analysis)) ||
		    analysis.Get() == nullptr)
			return DD_OK;

		// DirectWrite answers an empty rectangle for a glyph with no ink.
		RECT ink{};
		if (FAILED(analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &ink)) || ink.left >= ink.right ||
		    ink.top >= ink.bottom)
			return DD_OK;

		RECT box{};
		box.left = std::min<LONG>(-static_cast<LONG>(glyph_spacing), ink.left - static_cast<LONG>(glyph_spacing));
		box.top = -base_render;
		box.right = ink.right + glyph_spacing;
		box.bottom = box.top + line_height;
		const auto width = static_cast<int32_t>(box.right - box.left);
		if (width <= 0 || line_height <= 0) return DD_OK;

		out.left = static_cast<int32_t>(box.left);
		out.width = width;
		out.height = line_height;
		const auto w = static_cast<size_t>(width);
		const auto h = static_cast<size_t>(line_height);
		if (out.pixels.len < w * h) return DD_TOO_SMALL;

		call_memory scratch(scratch_, scratch_size_);
		pmr_vector<uint8_t> alpha(w * h * 3, uint8_t{0}, scratch.get());
		if (FAILED(analysis->CreateAlphaTexture(DWRITE_TEXTURE_CLEARTYPE_3x1, &box, alpha.data(),
		                                        static_cast<UINT32>(alpha.size()))))
		{
			out.width = 0;
			out.height = 0;
			return DD_OK;
		}

		// Coverage is the mean of the three subpixel alphas.
		for (size_t y = 0; y < h; ++y)
		{
			for (size_t x = 0; x < w; ++x)
			{
				const uint8_t* const src = alpha.data() + (y * w + x) * 3;
				out.pixels.p[y * w + x] = static_cast<uint8_t>((src[0] + src[1] + src[2]) / 3);
			}
		}
		return DD_OK;
	}

	dd_status dwrite_host::breaks(const dd_string text, const dd_slice_u32 out, size_t* const count)
	{
		*count = 0;
		if (text.len == 0) return DD_OK;

		call_memory scratch(scratch_, scratch_size_);
		std::pmr::memory_resource* const mr = scratch.get();
		const auto units = make_text_units(text, mr);
		const auto n16 = units.units.size();

		// A unit no analysis reports is kept from breaking.
		DWRITE_LINE_BREAKPOINT none{};
		none.breakConditionBefore = static_cast<UINT8>(DWRITE_BREAK_CONDITION_MAY_NOT_BREAK);
		none.breakConditionAfter = static_cast<UINT8>(DWRITE_BREAK_CONDITION_MAY_NOT_BREAK);
		pmr_vector<DWRITE_LINE_BREAKPOINT> breakpoints(n16, none, mr);

		break_source source(units.units);
		break_sink sink(breakpoints);
		if (FAILED(analyzer->AnalyzeLineBreakpoints(&source, 0, static_cast<UINT32>(n16), &sink))) return DD_IO;

		// A break is allowed before unit k where either side allows it, and never inside a surrogate pair.
		const auto is_break = [&breakpoints, &units](const size_t k)
		{
			const bool allowed = breakpoints[k - 1].breakConditionAfter != DWRITE_BREAK_CONDITION_MAY_NOT_BREAK ||
			                     breakpoints[k].breakConditionBefore == DWRITE_BREAK_CONDITION_MUST_BREAK;
			return allowed && static_cast<size_t>(units.to16[units.to8[k]]) == k;
		};

		size_t total = 0;
		for (size_t k = 1; k < n16; ++k)
		{
			if (is_break(k)) ++total;
		}
		*count = total;
		if (total > out.len) return DD_TOO_SMALL;

		size_t written = 0;
		for (size_t k = 1; k < n16; ++k)
		{
			if (is_break(k)) out.p[written++] = units.to8[k];
		}
		return DD_OK;
	}

	dd_status dwrite_host::layout(const draw_text_request& request, draw_layout_out& out)
	{
		out.glyph_count = 0;
		out.line_count = 0;
		out.extent = ld_size{0, 0};
		if (request.text.len == 0) return DD_OK;
		if (request.text.len > UINT32_MAX || !spans_cover(request.spans, request.text.len)) return DD_INVALID_ARGUMENT;

		call_memory scratch(scratch_, scratch_size_);
		std::pmr::memory_resource* const mr = scratch.get();
		const auto text = make_text_units(request.text, mr);
		const auto n16 = static_cast<uint32_t>(text.units.size());
		pmr_vector<span16> spans(mr);
		spans.reserve(request.spans.len);
		for (size_t k = 0; k < request.spans.len; ++k)
		{
			const auto& s = request.spans.p[k];
			const uint32_t primary = primary_of(s.face);
			if (primary == 0) return DD_INVALID_ARGUMENT;
			spans.push_back(span16{text.to16[s.begin], utf16_at_or_after(text, s.end), primary});
		}

		// The first span's face is the layout's format. A box is a finite width or height: INT32_MAX is no limit, and a
		// width of zero or less aligns to the left.
		const uint32_t first = spans.front().primary;
		const ComPtr<IDWriteTextFormat> format = faces_[first - 1].format;
		const bool wrap = request.wrap && request.width > 0;
		const bool has_width = request.width > 0 && request.width != INT32_MAX;
		const bool has_box = request.height > 0 && request.height != INT32_MAX;
		ComPtr<IDWriteTextLayout> text_layout;
		if (FAILED(factory->CreateTextLayout(text.units.c_str(), n16, format.Get(),
		                                     has_width ? static_cast<float>(request.width) : FLT_MAX,
		                                     has_box ? static_cast<float>(request.height) : FLT_MAX, &text_layout)) ||
		    text_layout.Get() == nullptr)
			return DD_IO;

		text_layout->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
		text_layout->SetTextAlignment(has_width ? alignment_of(request.align) : DWRITE_TEXT_ALIGNMENT_LEADING);
		// Without a box the lines start at the top; centring them in an unbounded box would push them far away.
		text_layout->SetParagraphAlignment(has_box ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
		                                           : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
		const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
		text_layout->SetTrimming(&trimming, nullptr);

		for (const auto& s : spans)
		{
			if (s.primary == first || s.begin == s.end) continue;
			const auto& p = faces_[s.primary - 1];
			const DWRITE_TEXT_RANGE range{s.begin, s.end - s.begin};
			text_layout->SetFontCollection(p.collection.Get(), range);
			text_layout->SetFontFamilyName(p.name.c_str(), range);
			text_layout->SetFontWeight(static_cast<DWRITE_FONT_WEIGHT>(p.weight), range);
			text_layout->SetFontStyle(p.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, range);
			text_layout->SetFontSize(p.em, range);
		}

		UINT32 line_total = 0;
		text_layout->GetLineMetrics(nullptr, 0, &line_total);
		pmr_vector<DWRITE_LINE_METRICS> line_metrics(line_total, mr);
		if (line_total == 0 || FAILED(text_layout->GetLineMetrics(line_metrics.data(), line_total, &line_total)) ||
		    line_metrics.empty())
			return DD_IO;
		const auto line_count = static_cast<uint32_t>(line_metrics.size());

		pmr_vector<uint32_t> starts(static_cast<size_t>(line_count), uint32_t{0}, mr);
		uint32_t at = 0;
		for (uint32_t k = 0; k < line_count; ++k)
		{
			starts[k] = std::min(at, n16);
			at += line_metrics[k].length;
		}

		// The layout's lines sit in the box with the paragraph alignment applied, so the first line's top is the shift
		// every line and glyph carries.
		DWRITE_HIT_TEST_METRICS first_line{};
		FLOAT caret_x = 0.0f;
		FLOAT caret_y = 0.0f;
		const float shift = SUCCEEDED(text_layout->HitTestTextPosition(0, FALSE, &caret_x, &caret_y, &first_line))
		                        ? first_line.top
		                        : 0.0f;

		pmr_vector<pending_glyph> pending(mr);
		glyph_collector collector(*this, text, spans, starts, pending, mr);
		const HRESULT drawn = text_layout->Draw(nullptr, &collector, 0.0f, 0.0f);
		if (collector.status() != DD_OK) return collector.status();
		if (FAILED(drawn)) return DD_IO;

		DWRITE_TEXT_METRICS text_metrics{};
		if (FAILED(text_layout->GetMetrics(&text_metrics))) return DD_IO;
		out.extent = ld_size{measured_width(text_layout.Get(), text_metrics), round_up_float(text_metrics.height)};

		const auto glyph_total = pending.size();
		out.glyph_count = glyph_total;
		out.line_count = line_count;
		if (glyph_total > out.glyphs.len || line_count > out.lines.len) return DD_TOO_SMALL;

		// A stable sort of the glyphs by line, done as a counting sort: line_first[k] is the index of line k's first
		// glyph, and each glyph goes after the glyphs of its line that DirectWrite drew before it.
		pmr_vector<size_t> line_first(static_cast<size_t>(line_count) + 1, size_t{0}, mr);
		for (const auto& p : pending) ++line_first[p.line + 1];
		for (uint32_t k = 0; k < line_count; ++k) line_first[k + 1] += line_first[k];
		pmr_vector<size_t> next(line_first.begin(), line_first.end() - 1, mr);
		pmr_vector<float> widths(static_cast<size_t>(line_count), 0.0f, mr);
		for (const auto& p : pending)
		{
			out.glyphs.p[next[p.line]++] = p.glyph;
			widths[p.line] += p.glyph.advance;
		}

		float top = shift;
		for (uint32_t k = 0; k < line_count; ++k)
		{
			const auto& m = line_metrics[k];
			draw_line& line = out.lines.p[k];
			line.glyph_first = static_cast<uint32_t>(line_first[k]);
			line.glyph_count = static_cast<uint32_t>(line_first[k + 1] - line_first[k]);
			const uint32_t end = std::min(starts[k] + m.length, n16);
			line.begin = text.to8[starts[k]];
			line.end = text.to8[end];
			line.top = top;
			line.height = m.height;
			line.width = widths[k];
			line.paragraph_end = (end == n16 || (end > starts[k] && is_hard_break(text.units[end - 1]))) ? 1u : 0u;
			top += m.height;
		}
		return DD_OK;
	}
}

// The host's one block: its record, rounded to 16, then the names, then the scratch. An allocator aligns to 8 at least.
static_assert(alignof(dwrite_host) <= 8, "the host's record is placed in an allocator's block");
static constexpr size_t draw_dwrite_state_bytes = (sizeof(dwrite_host) + 15) & ~size_t{15};
static constexpr size_t draw_dwrite_block_bytes = draw_dwrite_state_bytes + names_bytes + scratch_bytes;

extern "C"
{
static draw_face draw_dwrite_face_open(void* const ctx, const draw_face_desc* const desc)
{
	try
	{
		return host_of(ctx).open_face(desc);
	}
	catch (...)
	{
		return 0;
	}
}

static dd_status draw_dwrite_face_metrics(void* const ctx, const draw_face face, draw_face_metrics* const out)
{
	if (out == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		return host_of(ctx).face_metrics(face, out);
	}
	catch (...)
	{
		return exception_status();
	}
}

static dd_status draw_dwrite_layout(void* const ctx, const draw_text_request* const request, draw_layout_out* const out)
{
	if (request == nullptr || out == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		return host_of(ctx).layout(*request, *out);
	}
	catch (...)
	{
		return exception_status();
	}
}

static dd_status draw_dwrite_breaks(void* const ctx, const dd_string text, const dd_slice_u32 out, size_t* const count)
{
	if (count == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		return host_of(ctx).breaks(text, out, count);
	}
	catch (...)
	{
		return exception_status();
	}
}

static dd_status draw_dwrite_glyph(void* const ctx, const draw_face face, const uint32_t index,
                                   draw_glyph_raster* const out)
{
	if (out == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		return host_of(ctx).glyph(face, index, *out);
	}
	catch (...)
	{
		return exception_status();
	}
}

static dd_status draw_dwrite_installed_family(void* const ctx, const dd_string name, const dd_slice_u8 out,
                                              size_t* const len)
{
	if (len == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		return host_of(ctx).installed_family(name, out, len);
	}
	catch (...)
	{
		return exception_status();
	}
}

static dd_status draw_dwrite_generic_family(void* const ctx, const dd_string generic, const dd_slice_u8 out,
                                            size_t* const len)
{
	if (len == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		return host_of(ctx).generic_family(generic, out, len);
	}
	catch (...)
	{
		return exception_status();
	}
}

static dd_status draw_dwrite_icon_font(void* const ctx, const dd_view_u8 bytes, const dd_string family)
{
	try
	{
		return host_of(ctx).icon_font(bytes, family);
	}
	catch (...)
	{
		return exception_status();
	}
}

dd_status draw_dwrite_host_create(const dd_allocator* const alloc, draw_text_host* const host)
{
	if (alloc == nullptr || host == nullptr) return DD_INVALID_ARGUMENT;
	try
	{
		ComPtr<IDWriteFactory> factory;
		if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
		                               reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
		    factory.Get() == nullptr)
			return DD_UNSUPPORTED;

		const auto registered = register_icon_loaders(factory.Get());
		if (registered != DD_OK) return registered;

		ComPtr<IDWriteFontCollection> system_fonts;
		ComPtr<IDWriteTextAnalyzer> analyzer;
		if (FAILED(factory->GetSystemFontCollection(&system_fonts, FALSE)) || system_fonts.Get() == nullptr ||
		    FAILED(factory->CreateTextAnalyzer(&analyzer)) || analyzer.Get() == nullptr)
			return DD_UNSUPPORTED;

		// One block holds the host, its names and its scratch, so the host's memory is made once, here.
		constexpr size_t state_bytes = draw_dwrite_state_bytes;
		void* const memory = dd_alloc(alloc, draw_dwrite_block_bytes);
		if (memory == nullptr) return DD_NO_MEMORY;
		auto* const bytes = static_cast<uint8_t*>(memory);
		dwrite_host* state = nullptr;
		try
		{
			state = new (memory)
				dwrite_host(bytes + state_bytes, names_bytes, bytes + state_bytes + names_bytes, scratch_bytes);
		}
		catch (...)
		{
			dd_free(alloc, memory, draw_dwrite_block_bytes);
			throw;
		}
		state->factory = factory;
		state->analyzer = analyzer;
		state->system_fonts = system_fonts;

		host->ctx = state;
		host->face_open = draw_dwrite_face_open;
		host->face_metrics = draw_dwrite_face_metrics;
		host->layout = draw_dwrite_layout;
		host->breaks = draw_dwrite_breaks;
		host->glyph = draw_dwrite_glyph;
		host->installed_family = draw_dwrite_installed_family;
		host->generic_family = draw_dwrite_generic_family;
		host->icon_font = draw_dwrite_icon_font;
		return DD_OK;
	}
	catch (...)
	{
		return exception_status();
	}
}

void draw_dwrite_host_destroy(draw_text_host* const host, const dd_allocator* const alloc)
{
	if (host == nullptr || host->ctx == nullptr) return;
	try
	{
		auto* const state = static_cast<dwrite_host*>(host->ctx);
		state->~dwrite_host();
		dd_free(alloc, state, draw_dwrite_block_bytes);
		*host = draw_text_host{};
	}
	catch (...)
	{
	}
}
}
