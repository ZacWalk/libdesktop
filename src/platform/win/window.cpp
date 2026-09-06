// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Native Windows windows. The class below reports the window's native events without
// knowing what is drawn in it; the portable owner receives all painting and input decisions.

#include "libdesktop/platform.h"
#include "libdesktop/platform/win32.h"
#include "../tasks_internal.h"
#include "../threads_internal.h"
#include "../window_metrics.h"
#include "uia_internal.h"

#include <Dbt.h>
#include <dwmapi.h>
#include <imm.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wtsapi32.h>
#include <windowsx.h>

#include <cmath>
#include <map>

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) static_cast<int>(static_cast<short>(LOWORD(lp)))
#endif
#ifndef GET_Y_LPARAM
#define GET_Y_LPARAM(lp) static_cast<int>(static_cast<short>(HIWORD(lp)))
#endif

extern platform::app* g_platform_app;
extern std::atomic_bool number_format_invalid;
extern void dispatch_frame_tick_if_due();

extern const unsigned char libdesktop_cursor_hand[];
extern const std::size_t libdesktop_cursor_hand_size;
extern const unsigned char libdesktop_cursor_hand_down[];
extern const std::size_t libdesktop_cursor_hand_down_size;
extern const unsigned char libdesktop_cursor_hand_up[];
extern const std::size_t libdesktop_cursor_hand_up_size;
extern const unsigned char libdesktop_cursor_move[];
extern const std::size_t libdesktop_cursor_move_size;
extern const unsigned char libdesktop_cursor_select[];
extern const std::size_t libdesktop_cursor_select_size;
extern const unsigned char libdesktop_cursor_zoom[];
extern const std::size_t libdesktop_cursor_zoom_size;

namespace
{
	// The executable's icon is the shell's conventional resource ID. Unlike the desktop UI assets,
	// this is deliberately supplied by the executable rather than by libdesktop-platform.
	constexpr int icon_id = 1;

	constexpr UINT wm_ncuah_draw_caption = 0xae;
	constexpr UINT wm_ncuah_draw_frame = 0xaf;
	constexpr UINT wm_pointer_wheel = 0x024e;
	constexpr UINT wm_pointer_hwheel = 0x024f;

	uint16_t read_u16(const unsigned char* const data)
	{
		return static_cast<uint16_t>(data[0]) | static_cast<uint16_t>(data[1]) << 8;
	}

	uint32_t read_u32(const unsigned char* const data)
	{
		return static_cast<uint32_t>(data[0]) | static_cast<uint32_t>(data[1]) << 8 |
		       static_cast<uint32_t>(data[2]) << 16 | static_cast<uint32_t>(data[3]) << 24;
	}

	HCURSOR create_cursor(const unsigned char* const file, const std::size_t file_size)
	{
		// A .cur file has an ICONDIR followed by one or more image entries. CreateIconFromResourceEx
		// expects the image resource instead: a LOCALHEADER containing the hotspot, then the image.
		if (!file || file_size < 22 || read_u16(file) != 0 || read_u16(file + 2) != 2 || read_u16(file + 4) == 0)
			return nullptr;

		const auto image_size = static_cast<std::size_t>(read_u32(file + 14));
		const auto image_offset = static_cast<std::size_t>(read_u32(file + 18));
		if (image_size == 0 || image_offset < 22 || image_offset > file_size || image_size > file_size - image_offset)
			return nullptr;

		std::vector<unsigned char> resource(4 + image_size);
		resource[0] = file[10];
		resource[1] = file[11];
		resource[2] = file[12];
		resource[3] = file[13];
		std::memcpy(resource.data() + 4, file + image_offset, image_size);

		// Zero desired dimensions plus LR_DEFAULTSIZE is the same system-metric scaling LoadCursor
		// applies, while the LOCALHEADER above preserves the .cur file's hotspot.
		return static_cast<HCURSOR>(CreateIconFromResourceEx(resource.data(), static_cast<DWORD>(resource.size()),
		                                                     FALSE, 0x00030000, 0, 0, LR_DEFAULTSIZE));
	}

	struct resources_t
	{
		HCURSOR link = nullptr;
		HCURSOR normal = nullptr;
		HCURSOR zoom = nullptr;
		HCURSOR move = nullptr;
		HCURSOR size_all = nullptr;
		HCURSOR left_right = nullptr;
		HCURSOR up_down = nullptr;
		HCURSOR hand_up = nullptr;
		HCURSOR hand_down = nullptr;
		HCURSOR select = nullptr;
		HCURSOR text_select = nullptr;
		HICON app_icon_32 = nullptr;
		HICON app_icon_64 = nullptr;
		bool initialized = false;

		void init()
		{
			if (initialized) return;
			initialized = true;
			const auto instance = get_resource_instance ? get_resource_instance : GetModuleHandleW(nullptr);
			link = create_cursor(libdesktop_cursor_hand, libdesktop_cursor_hand_size);
			normal = LoadCursorW(nullptr, IDC_ARROW);
			zoom = create_cursor(libdesktop_cursor_zoom, libdesktop_cursor_zoom_size);
			move = create_cursor(libdesktop_cursor_move, libdesktop_cursor_move_size);
			size_all = LoadCursorW(nullptr, IDC_SIZEALL);
			left_right = LoadCursorW(nullptr, IDC_SIZEWE);
			up_down = LoadCursorW(nullptr, IDC_SIZENS);
			hand_up = create_cursor(libdesktop_cursor_hand_up, libdesktop_cursor_hand_up_size);
			hand_down = create_cursor(libdesktop_cursor_hand_down, libdesktop_cursor_hand_down_size);
			select = create_cursor(libdesktop_cursor_select, libdesktop_cursor_select_size);
			text_select = LoadCursorW(nullptr, IDC_IBEAM);
			app_icon_32 = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(icon_id), IMAGE_ICON, 32, 32, 0));
			app_icon_64 = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(icon_id), IMAGE_ICON, 64, 64, 0));
		}
	};

	resources_t resources;

	HCURSOR cursor_for(const platform::cursor cursor)
	{
		resources.init();
		switch (cursor)
		{
		case platform::cursor::none: return nullptr;
		case platform::cursor::normal: return resources.normal;
		case platform::cursor::link: return resources.link;
		case platform::cursor::zoom: return resources.zoom;
		case platform::cursor::select: return resources.select;
		case platform::cursor::text_select: return resources.text_select;
		case platform::cursor::move: return resources.move;
		case platform::cursor::size_all: return resources.size_all;
		case platform::cursor::left_right: return resources.left_right;
		case platform::cursor::up_down: return resources.up_down;
		case platform::cursor::hand_up: return resources.hand_up;
		case platform::cursor::hand_down: return resources.hand_down;
		default: return resources.normal;
		}
	}

	void track_mouse_leave(const HWND hwnd)
	{
		TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, HOVER_DEFAULT};
		TrackMouseEvent(&tme);
	}

	void track_nonclient_leave(const HWND hwnd)
	{
		TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd, HOVER_DEFAULT};
		TrackMouseEvent(&tme);
	}

	core::recti rect_from(const RECT& r)
	{
		return {r.left, r.top, r.right, r.bottom};
	}

	RECT rect_to(const core::recti& r)
	{
		return {r.left, r.top, r.right, r.bottom};
	}

	core::recti monitor_rect(const core::recti bounds, const bool work)
	{
		const auto r = rect_to(bounds);
		const auto monitor = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
		MONITORINFO info{sizeof(info)};
		if (monitor && GetMonitorInfoW(monitor, &info)) return rect_from(work ? info.rcWork : info.rcMonitor);

		RECT fallback{};
		if (work && SystemParametersInfoW(SPI_GETWORKAREA, 0, &fallback, 0)) return rect_from(fallback);
		fallback = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
		return rect_from(fallback);
	}

	platform::key_state pointer_keys(const UINT message, const WPARAM parameter)
	{
		if (message == wm_pointer_wheel || message == wm_pointer_hwheel) return platform::current_key_state();
		platform::key_state result;
		result.control = (parameter & MK_CONTROL) != 0 || GetAsyncKeyState(VK_CONTROL) < 0;
		result.shift = (parameter & MK_SHIFT) != 0 || GetAsyncKeyState(VK_SHIFT) < 0;
		result.alt = GetAsyncKeyState(VK_MENU) < 0;
		return result;
	}

	platform::key_state drop_keys(const DWORD state)
	{
		return {
			(state & MK_CONTROL) != 0 || GetAsyncKeyState(VK_CONTROL) < 0,
			(state & MK_SHIFT) != 0 || GetAsyncKeyState(VK_SHIFT) < 0,
			(state & MK_ALT) != 0 || GetAsyncKeyState(VK_MENU) < 0,
		};
	}

	// Whether a key-down with Ctrl and Alt held types a character on the keyboard's layout: AltGr, which Windows
	// reports as Ctrl+Alt, rather than a Ctrl+Alt shortcut. The key state is the message's own. Flag 4 keeps
	// ToUnicodeEx from consuming a pending dead key, so asking leaves what TranslateMessage then types unchanged.
	bool types_with_alt_graph(const WPARAM key, const LPARAM lparam)
	{
		BYTE state[256]{};
		if (!GetKeyboardState(state)) return false;
		if ((state[VK_CONTROL] & 0x80) == 0 || (state[VK_MENU] & 0x80) == 0) return false;
		wchar_t typed[8]{};
		const auto scan = static_cast<UINT>((lparam >> 16) & 0xff);
		const auto count = ToUnicodeEx(static_cast<UINT>(key), scan, state, typed, static_cast<int>(std::size(typed)),
		                               4, GetKeyboardLayout(0));
		// A negative count is a dead key, which types the character the next key completes.
		return count < 0 || (count > 0 && typed[0] >= L' ' && typed[0] != 0x7f);
	}

	UINT window_dpi(const HWND hwnd)
	{
		using get_dpi_for_window = UINT(WINAPI*)(HWND);
		static const auto proc = reinterpret_cast<get_dpi_for_window>(
			GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
		if (proc && hwnd) return std::max<UINT>(96, proc(hwnd));
		const auto dc = GetDC(hwnd);
		const auto dpi = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX)) : 96u;
		if (dc) ReleaseDC(hwnd, dc);
		return std::max<UINT>(96, dpi);
	}

	core::sizei window_size_for_client(const core::sizei client, const DWORD style, const DWORD ex_style,
	                                   const UINT dpi)
	{
		RECT rect{0, 0, std::max<LONG>(0, client.cx), std::max<LONG>(0, client.cy)};
		using adjust_for_dpi = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
		static const auto adjust = reinterpret_cast<adjust_for_dpi>(
			GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
		const auto adjusted = adjust ? adjust(&rect, style, FALSE, ex_style, dpi) != FALSE
		                             : AdjustWindowRectEx(&rect, style, FALSE, ex_style) != FALSE;
		return adjusted ? core::sizei{rect.right - rect.left, rect.bottom - rect.top}
		                : core::sizei{std::max<LONG>(0, rect.right), std::max<LONG>(0, rect.bottom)};
	}

	platform::app* active_app();

	class win_window final : public platform::window, public IDropTarget
	{
	public:
		platform::window_options _options;
		platform::window_events& _events;
		HWND _hwnd = nullptr;
		HCURSOR _cursor = nullptr;
		uint32_t _disable_count = 0;
		bool _nonclient_tracking = false;
		bool _first_nccalc = true;
		bool _composition = false;
		bool _full_screen = false;
		bool _window_region_initialized = false;
		core::recti _window_region;
		bool _ime_caret = false;
		wchar_t _pending_high_surrogate = 0;
		WINDOWPLACEMENT _restore_placement{sizeof(WINDOWPLACEMENT)};
		LONG_PTR _restore_style = 0;
		LONG_PTR _restore_ex_style = 0;
		ULONGLONG _zoom_distance = 0;
		core::pointi _pan_start;
		ComPtr<IDataObject> _drag_data;
		double _scale = 1.0;
		double _resize_scale = 1.0;
		bool _accepts_drops = false;
		bool _caption_tracked = false;
		// The window asked for the pointer and has not let go of it: losing it now is someone else's doing.
		bool _capturing = false;
		platform::accessibility_provider* _accessibility = nullptr;
		platform::win_detail::uia_window_bridge* _uia_bridge = nullptr;

		win_window(const platform::window_options& options, platform::window_events& events) :
			platform::window(platform::window_backend::win32), _options(options), _events(events),
			_cursor(cursor_for(platform::cursor::normal)), _resize_scale(options.resize_scale()),
			_accepts_drops(options.accepts_drops())
		{
		}

		~win_window() override
		{
			platform::win_detail::detach_uia_bridge(_uia_bridge);
			if (_hwnd && IsWindow(_hwnd))
			{
				SetWindowLongPtrW(_hwnd, GWLP_USERDATA, 0);
				DestroyWindow(_hwnd);
			}
			_hwnd = nullptr;
		}

		void set_accessibility_provider(platform::accessibility_provider* const provider) override
		{
			_accessibility = provider;
			if (!provider) platform::win_detail::detach_uia_bridge(_uia_bridge);
		}

		platform::window_events* events() const { return &_events; }

		bool is_child() const { return _options.kind() == platform::window_kind::child; }

		bool is_drawn_caption() const { return _options.drawn_caption() && !is_child(); }

		win_window* root_window()
		{
			auto* result = this;
			while (result->is_child() && result->_options.parent)
			{
				auto* parent = result->_options.parent->backend() == platform::window_backend::win32
				                   ? static_cast<win_window*>(result->_options.parent)
				                   : nullptr;
				if (!parent || parent == result) break;
				result = parent;
			}
			return result;
		}

		LRESULT resize_hit(core::pointi loc) const;

		void sync_enabled()
		{
			if (_hwnd) EnableWindow(_hwnd, _disable_count == 0);
		}

		void created();
		void destroyed();
		void update_composition();
		void update_region();
		LRESULT nonclient_hit(LPARAM lparam);
		bool caption_point(LPARAM lparam, core::pointi& loc) const;
		LRESULT caption_message(UINT message, WPARAM wparam, LPARAM lparam, bool& handled);
		void send_system_event(platform::os_event_type event);
		void handle_dpi_changed(LPARAM lparam, WPARAM wparam);
		void handle_char(wchar_t value);
		void handle_gesture(LPARAM lparam);
		LRESULT handle_nc_calc_size(WPARAM wparam, LPARAM lparam);
		LRESULT handle_get_min_max_info(LPARAM lparam, bool& handled) const;
		LRESULT handle_keyboard_message(UINT message, WPARAM wparam, LPARAM lparam, bool& handled);
		LRESULT handle_pointer_message(UINT message, WPARAM wparam, LPARAM lparam, bool& handled);
		LRESULT handle_system_message(UINT message, WPARAM wparam, LPARAM lparam, bool& handled);
		LRESULT handle_ime_composition(LPARAM lparam);
		LRESULT paint();
		LRESULT message(UINT message, WPARAM wparam, LPARAM lparam);

		static std::optional<platform::pointer_button> button_for(UINT message, WPARAM wparam);

		// IDropTarget is kept alive by the HWND until RevokeDragDrop in WM_DESTROY.
		STDMETHOD(QueryInterface)(REFIID iid, void** object) noexcept override;
		STDMETHOD_(ULONG, AddRef)() noexcept override { return 1; }
		STDMETHOD_(ULONG, Release)() noexcept override { return 1; }
		STDMETHODIMP DragEnter(IDataObject* object, DWORD state, POINTL point, DWORD* effect) override;
		STDMETHODIMP DragOver(DWORD state, POINTL point, DWORD* effect) override;
		STDMETHODIMP DragLeave() override;
		STDMETHODIMP Drop(IDataObject* object, DWORD state, POINTL point, DWORD* effect) override;

		platform::native_window_handle native_handle() const override;
		platform::window_kind kind() const override;
		platform::window* root() override;
		void destroy() override;
		core::recti bounds() const override;
		void set_bounds(core::recti value, bool visible) override;
		core::sizei client_extent() const override;
		void show(bool show_window) override;
		bool is_visible() const override;
		void enable(bool enable_window) override;
		bool is_enabled() const override;
		void set_title(std::string_view text) override;
		std::string title() const override;
		void focus() override;
		bool has_focus() const override;
		void capture(bool capture_window) override;
		void set_cursor(platform::cursor cursor) override;
		core::pointi cursor_location() const override;
		core::pointi client_to_screen(core::pointi point) const override;
		core::pointi screen_to_client(core::pointi point) const override;
		double scale() const override;
		void set_resize_scale(double scale) override;
		void invalidate(core::recti value) override;
		void update_now() override;
		void scroll(int dx, int dy, core::recti value) override;
		void start_timer(uint32_t id, std::chrono::milliseconds interval) override;
		void stop_timer(uint32_t id) override;
		bool is_minimized() const override;
		bool is_maximized() const override;
		bool is_occluded() const override;
		void sys_command(platform::sys_command_type command) override;
		void full_screen(bool full) override;
		bool is_full_screen() const override;
		bool presents_caption_button() const override;
		void set_text_input(bool active, core::recti caret) override;
		void save_placement(const platform::setting_file_ptr& store, std::string_view name) override;
		bool is_hidden_from_desktop() const override;
		platform::window_placement placement() const override;
		void set_dark_caption(bool dark) override;
		bool post_key(platform::key k, bool down, bool repeat) override;
		bool post_pointer(platform::pointer_action action, platform::pointer_button button, core::pointi loc) override;
		bool post_focus(bool focused) override;

		// What posted input holds down, as the messages a keyboard and mouse send carry it.
		bool _posted_alt = false;
		WPARAM _posted_buttons = 0;
	};

	// The application's windows, by handle: one destroyed since is passed over.
	std::vector<HWND> app_windows;

	void win_window::created()
	{
		_scale = window_dpi(_hwnd) / 96.0;
		if (_options.kind() == platform::window_kind::app)
		{
			set_app_wnd(_hwnd);
			if (resources.app_icon_64)
				SendMessageW(_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(resources.app_icon_64));
			if (resources.app_icon_32)
				SendMessageW(_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(resources.app_icon_32));
			WTSRegisterSessionNotification(_hwnd, NOTIFY_FOR_THIS_SESSION);
			update_composition();
		}
		if (auto e = events()) e->on_event(platform::window_created_event{this});
	}

	void win_window::destroyed()
	{
		if (_options.kind() == platform::window_kind::app)
		{
			WTSUnRegisterSessionNotification(_hwnd);
			if (app_wnd() == _hwnd) set_app_wnd(nullptr);
		}
		if (_ime_caret) DestroyCaret();
		_ime_caret = false;
		if (_accepts_drops) RevokeDragDrop(_hwnd);
		if (auto e = events()) e->on_event(platform::window_destroyed_event{});
	}

	void win_window::update_composition()
	{
		BOOL enabled = FALSE;
		DwmIsCompositionEnabled(&enabled);
		_composition = enabled != FALSE;
		if (is_drawn_caption() && _composition)
		{
			const auto style = static_cast<uint32_t>(GetWindowLongPtrW(_hwnd, GWL_STYLE));
			const auto shadow = _full_screen ? 0 : 1;
			const auto shadow_at_bottom = platform::can_present_maximize_caption_button(::windows_release(), style);
			const MARGINS margins{0, 0, shadow_at_bottom ? 0 : shadow, shadow_at_bottom ? shadow : 0};
			DwmExtendFrameIntoClientArea(_hwnd, &margins);
			const auto policy = DWMNCRP_ENABLED;
			DwmSetWindowAttribute(_hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
		}
		update_region();
	}

	void win_window::update_region()
	{
		if (!is_drawn_caption()) return;
		RECT region{};
		bool use_region = false;
		if (IsZoomed(_hwnd))
		{
			WINDOWINFO info{sizeof(info)};
			if (GetWindowInfo(_hwnd, &info))
			{
				region = {info.rcClient.left - info.rcWindow.left, info.rcClient.top - info.rcWindow.top,
				          info.rcClient.right - info.rcWindow.left, info.rcClient.bottom - info.rcWindow.top};
				use_region = true;
			}
		}
		else if (!_composition)
		{
			region = {0, 0, 32767, 32767};
			use_region = true;
		}

		const core::recti wanted = use_region ? rect_from(region) : core::recti{};
		if (_window_region_initialized && wanted == _window_region) return;
		_window_region_initialized = true;
		_window_region = wanted;
		HRGN rgn = use_region ? CreateRectRgnIndirect(&region) : nullptr;
		if (use_region && !rgn) return;
		if (!SetWindowRgn(_hwnd, rgn, TRUE) && rgn) DeleteObject(rgn);
	}

	bool monitor_has_autohide_taskbar_uncached(const UINT edge, const HMONITOR monitor)
	{
		APPBARDATA taskbar_data_for_getautohidebar = {sizeof(APPBARDATA), nullptr, 0, edge};
		taskbar_data_for_getautohidebar.hWnd = GetForegroundWindow();
		// ABM_GETAUTOHIDEBAR is the precise query, but it can fail on a secondary monitor.
		// Fall back to the shell's global autohide state and its reported edge in that case.
		auto taskbar = reinterpret_cast<HWND>(SHAppBarMessage(ABM_GETAUTOHIDEBAR, &taskbar_data_for_getautohidebar));
		if (!IsWindow(taskbar))
		{
			APPBARDATA taskbar_data = {sizeof(APPBARDATA), nullptr, 0, 0};
			const auto taskbar_state = SHAppBarMessage(ABM_GETSTATE, &taskbar_data);
			if (!(taskbar_state & ABS_AUTOHIDE)) return false;

			taskbar_data.hWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
			if (!IsWindow(taskbar_data.hWnd)) return false;
			SHAppBarMessage(ABM_GETTASKBARPOS, &taskbar_data);
			if (taskbar_data.uEdge == edge) taskbar = taskbar_data.hWnd;
		}

		if (IsWindow(taskbar))
		{
			if (MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST) == monitor) return true;
			// MonitorFromWindow can report the wrong monitor for a taskbar on a secondary edge;
			// the cursor monitor is the reliable fallback used by the old platform layer.
			POINT cursor_pos{0, 0};
			GetCursorPos(&cursor_pos);
			if (MonitorFromPoint(cursor_pos, MONITOR_DEFAULTTONEAREST) == monitor) return true;
		}
		return false;
	}

	static bool monitor_has_autohide_taskbar_cached(const UINT edge, const HMONITOR monitor)
	{
		constexpr uint64_t cache_ms = 250;
		struct cache_entry
		{
			HMONITOR monitor = nullptr;
			uint64_t when = 0;
			bool value = false;
		};
		static cache_entry entries[4];
		static_assert(ABE_LEFT == 0 && ABE_TOP == 1 && ABE_RIGHT == 2 && ABE_BOTTOM == 3);

		if (edge > ABE_BOTTOM) return monitor_has_autohide_taskbar_uncached(edge, monitor);
		auto& entry = entries[edge];
		const auto now = GetTickCount64();
		if (entry.when != 0 && entry.monitor == monitor && (now - entry.when) < cache_ms) return entry.value;

		entry.monitor = monitor;
		entry.value = monitor_has_autohide_taskbar_uncached(edge, monitor);
		entry.when = GetTickCount64();
		return entry.value;
	}

	bool monitor_has_autohide_taskbar(const HMONITOR monitor, const UINT edge)
	{
		return monitor_has_autohide_taskbar_cached(edge, monitor);
	}

	LRESULT win_window::resize_hit(const core::pointi loc) const
	{
		if (!is_drawn_caption() || _full_screen || !_options.resizable() || is_maximized()) return HTCLIENT;
		using enum platform::detail::resize_edge;
		switch (platform::detail::resize_edge_at(client_extent(), loc, _scale * std::max(1.0, _resize_scale)))
		{
		case left: return HTLEFT;
		case right: return HTRIGHT;
		case top: return HTTOP;
		case bottom: return HTBOTTOM;
		case top_left: return HTTOPLEFT;
		case top_right: return HTTOPRIGHT;
		case bottom_left: return HTBOTTOMLEFT;
		case bottom_right: return HTBOTTOMRIGHT;
		case none: break;
		}
		return HTCLIENT;
	}

	LRESULT win_window::nonclient_hit(const LPARAM lparam)
	{
		if (_options.layered()) return HTTRANSPARENT;
		POINT screen{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
		POINT root_client = screen;
		auto* root = root_window();
		if (!root || !root->_hwnd) return DefWindowProcW(_hwnd, WM_NCHITTEST, 0, lparam);
		ScreenToClient(root->_hwnd, &root_client);
		const auto loc = core::pointi{root_client.x, root_client.y};
		if (const auto edge = root->resize_hit(loc); edge != HTCLIENT) return root == this ? edge : HTTRANSPARENT;

		const auto root_events = root->events();
		const auto hit = root_events ? root_events->hit_test(loc) : platform::hit_region::client;
		if (hit == platform::hit_region::control) return HTCLIENT;

		if (root != this)
		{
			if (hit == platform::hit_region::caption || hit == platform::hit_region::maximize_button)
				return HTTRANSPARENT;
			return DefWindowProcW(_hwnd, WM_NCHITTEST, 0, lparam);
		}

		if (is_drawn_caption())
		{
			if (hit == platform::hit_region::maximize_button && presents_caption_button()) return HTMAXBUTTON;
			if (hit == platform::hit_region::caption) return HTCAPTION;
			return HTCLIENT;
		}

		const auto result = DefWindowProcW(_hwnd, WM_NCHITTEST, 0, lparam);
		if (result == HTCLIENT)
		{
			if (hit == platform::hit_region::caption) return HTCAPTION;
			if (hit == platform::hit_region::maximize_button && presents_caption_button()) return HTMAXBUTTON;
		}
		return result;
	}

	bool win_window::caption_point(const LPARAM lparam, core::pointi& loc) const
	{
		POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
		ScreenToClient(_hwnd, &point);
		loc = {point.x, point.y};
		if (!presents_caption_button()) return false;
		if (auto e = events()) return e->hit_test(loc) == platform::hit_region::maximize_button;
		return false;
	}

	LRESULT win_window::caption_message(const UINT message, const WPARAM wparam, const LPARAM lparam, bool& handled)
	{
		handled = false;
		if (!is_drawn_caption()) return 0;
		core::pointi loc;
		if (message == WM_NCMOUSEMOVE)
		{
			const auto hit = wparam == HTMAXBUTTON && caption_point(lparam, loc);
			if (hit && !_nonclient_tracking)
			{
				track_nonclient_leave(_hwnd);
				_nonclient_tracking = true;
			}
			if (auto e = events())
			{
				if (hit)
					e->on_event(platform::window_caption_button_event{platform::caption_button_action::hover, loc});
				else if (_caption_tracked)
					e->on_event(platform::window_caption_button_event{platform::caption_button_action::leave, loc});
			}
			_caption_tracked = hit;
			return 0;
		}
		if (message == WM_NCMOUSELEAVE)
		{
			_nonclient_tracking = false;
			if (_caption_tracked)
			{
				if (auto e = events())
					e->on_event(platform::window_caption_button_event{platform::caption_button_action::leave, {}});
			}
			_caption_tracked = false;
			return 0;
		}
		if ((message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONDBLCLK) && wparam == HTMAXBUTTON)
		{
			caption_point(lparam, loc);
			if (auto e = events())
				e->on_event(platform::window_caption_button_event{platform::caption_button_action::press, loc});
			_caption_tracked = true;
			handled = true;
			return 0;
		}
		if (message == WM_NCLBUTTONUP && (_caption_tracked || wparam == HTMAXBUTTON))
		{
			const auto over = caption_point(lparam, loc);
			if (auto e = events())
				e->on_event(platform::window_caption_button_event{platform::caption_button_action::release, loc});
			// Released over the button, it stays lit, so it is still tracked for the leave that puts the light out.
			_caption_tracked = over;
			if (over && !_nonclient_tracking)
			{
				track_nonclient_leave(_hwnd);
				_nonclient_tracking = true;
			}
			handled = true;
			return 0;
		}
		return 0;
	}

	void win_window::send_system_event(const platform::os_event_type event)
	{
		if (auto e = events()) e->on_event(platform::window_system_event{event});
	}

	void win_window::handle_dpi_changed(const LPARAM lparam, const WPARAM wparam)
	{
		_scale = std::max<UINT>(1u, LOWORD(wparam)) / 96.0;
		if (auto e = events()) e->on_event(platform::window_scale_event{_scale});
		// A popup keeps its owner's size, and a presentation the monitor's it fills, whatever the new scale suggests.
		if (lparam && _options.kind() != platform::window_kind::popup &&
		    _options.kind() != platform::window_kind::presentation)
		{
			const auto suggested = reinterpret_cast<const RECT*>(lparam);
			SetWindowPos(_hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
			             suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
		}
	}

	void win_window::handle_char(const wchar_t value)
	{
		std::wstring text;
		if (value >= 0xd800 && value <= 0xdbff)
		{
			_pending_high_surrogate = value;
			return;
		}
		if (value >= 0xdc00 && value <= 0xdfff)
		{
			if (_pending_high_surrogate)
			{
				text.push_back(_pending_high_surrogate);
				text.push_back(value);
			}
			_pending_high_surrogate = 0;
		}
		else
		{
			_pending_high_surrogate = 0;
			if (value >= L' ') text.push_back(value);
		}
		if (!text.empty())
		{
			const auto utf8 = core::utf16_to_utf8(text);
			if (auto e = events()) e->on_event(platform::window_text_event{utf8});
		}
	}
	void win_window::handle_gesture(const LPARAM lparam)
	{
		GESTUREINFO info{sizeof(info)};
		const auto gesture = reinterpret_cast<HGESTUREINFO>(lparam);
		if (!GetGestureInfo(gesture, &info)) return;
		POINT point{info.ptsLocation.x, info.ptsLocation.y};
		ScreenToClient(_hwnd, &point);
		const core::pointi loc{point.x, point.y};
		if (info.dwID == GID_PAN)
		{
			if (info.dwFlags & GF_BEGIN) _pan_start = loc;
			if (auto e = events())
			{
				const auto phase = (info.dwFlags & GF_BEGIN) ? platform::gesture_phase::begin
				                   : (info.dwFlags & GF_END) ? platform::gesture_phase::end
				                                             : platform::gesture_phase::update;
				e->on_event(platform::gesture_event{platform::pan_gesture{phase, _pan_start, loc}});
			}
			CloseGestureInfoHandle(gesture);
			return;
		}
		if (info.dwID == GID_ZOOM)
		{
			if (info.dwFlags & GF_BEGIN)
			{
				_zoom_distance = info.ullArguments;
				if (auto e = events()) e->on_event(platform::gesture_event{platform::pinch_gesture{loc, 0, true}});
			}
			else if (_zoom_distance && info.ullArguments)
			{
				const auto delta = core::round(
					std::log(static_cast<double>(info.ullArguments) / static_cast<double>(_zoom_distance)) * 480.0);
				if (delta)
				{
					if (auto e = events())
						e->on_event(platform::gesture_event{platform::pinch_gesture{loc, delta, false}});
				}
				_zoom_distance = info.ullArguments;
			}
			if (info.dwFlags & GF_END) _zoom_distance = 0;
			CloseGestureInfoHandle(gesture);
			return;
		}
		CloseGestureInfoHandle(gesture);
	}

	LRESULT win_window::paint()
	{
		PAINTSTRUCT ps{};
		const auto dc = BeginPaint(_hwnd, &ps);
		if (dc)
		{
			if (_options.container())
			{
				const auto c = _options.background;
				const auto brush = CreateSolidBrush(RGB(core::get_r(c), core::get_g(c), core::get_b(c)));
				FillRect(dc, &ps.rcPaint, brush);
				DeleteObject(brush);
			}
			else if (auto e = events())
			{
				e->on_event(platform::window_paint_event{rect_from(ps.rcPaint)});
			}
			EndPaint(_hwnd, &ps);
		}
		return 0;
	}

	LRESULT win_window::handle_nc_calc_size(const WPARAM wparam, const LPARAM lparam)
	{
		if (!is_drawn_caption()) return DefWindowProcW(_hwnd, WM_NCCALCSIZE, wparam, lparam);
		if (_first_nccalc)
		{
			_first_nccalc = false;
			return DefWindowProcW(_hwnd, WM_NCCALCSIZE, wparam, lparam);
		}
		if (!wparam || !lparam) return DefWindowProcW(_hwnd, WM_NCCALCSIZE, wparam, lparam);

		auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
		RECT* client = &params->rgrc[0];
		auto monitor = MonitorFromWindow(_hwnd, MONITOR_DEFAULTTONULL);
		if (!monitor) monitor = MonitorFromRect(client, MONITOR_DEFAULTTONULL);
		if (!monitor) return 0;

		if (!_full_screen && IsZoomed(_hwnd))
		{
			MONITORINFO info{sizeof(info)};
			if (GetMonitorInfoW(monitor, &info)) *client = info.rcWork;
			constexpr int auto_hide_taskbar_thickness = 2;
			if (monitor_has_autohide_taskbar(monitor, ABE_LEFT)) client->left += auto_hide_taskbar_thickness;
			if (monitor_has_autohide_taskbar(monitor, ABE_TOP)) client->top += auto_hide_taskbar_thickness;
			if (monitor_has_autohide_taskbar(monitor, ABE_RIGHT)) client->right -= auto_hide_taskbar_thickness;
			if (monitor_has_autohide_taskbar(monitor, ABE_BOTTOM)) client->bottom -= auto_hide_taskbar_thickness;
		}

		const auto& old_client = params->rgrc[2];
		const auto changed = client->right - client->left != old_client.right - old_client.left ||
		                     client->bottom - client->top != old_client.bottom - old_client.top;
		// Returning WVR_REDRAW instead of DefWindowProc keeps the drawn caption's normal window
		// entirely client-area and prevents stale pixels being copied during resize.
		return changed ? WVR_REDRAW : 0;
	}

	LRESULT win_window::handle_get_min_max_info(const LPARAM lparam, bool& handled) const
	{
		if (!lparam || (_options.minimum_client().cx <= 0 && _options.minimum_client().cy <= 0 &&
		                _options.kind() != platform::window_kind::app))
			return 0;

		const auto style = static_cast<DWORD>(GetWindowLongPtrW(_hwnd, GWL_STYLE));
		const auto ex_style = static_cast<DWORD>(GetWindowLongPtrW(_hwnd, GWL_EXSTYLE));
		const auto minimum = _options.kind() == platform::window_kind::app &&
		                             _options.minimum_client().cx == 0 && _options.minimum_client().cy == 0
		                         ? core::sizei{640, 320}
		                         : _options.minimum_client();
		RECT r{0, 0, std::max(0, minimum.cx), std::max(0, minimum.cy)};
		AdjustWindowRectEx(&r, style, FALSE, ex_style);
		auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
		info->ptMinTrackSize.x = std::max<LONG>(info->ptMinTrackSize.x, static_cast<LONG>(r.right - r.left));
		info->ptMinTrackSize.y = std::max<LONG>(info->ptMinTrackSize.y, static_cast<LONG>(r.bottom - r.top));
		handled = true;
		return 0;
	}

	LRESULT win_window::handle_keyboard_message(const UINT message, const WPARAM wparam, const LPARAM lparam,
	                                            bool& handled)
	{
		switch (message)
		{
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
		{
			handled = true;
			const auto system = message == WM_SYSKEYDOWN;
			const auto e = events();
			auto keys = platform::current_key_state();
			// Bit 30 is the key's previous state: down already means the keyboard is repeating it.
			keys.repeat = (lparam & (LPARAM{1} << 30)) != 0;
			keys.alt_graph = types_with_alt_graph(wparam, lparam);
			if (e && e->on_event(platform::window_key_down_event{static_cast<platform::key>(wparam), keys, system}))
				return 0;
			// Translation is deliberately delayed until after the events have declined the key.
			// The application loop therefore must not call TranslateMessage for platform windows.
			MSG translated{};
			translated.hwnd = _hwnd;
			translated.message = message;
			translated.wParam = wparam;
			translated.lParam = lparam;
			TranslateMessage(&translated);
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		}
		case WM_KEYUP:
		case WM_SYSKEYUP:
		{
			handled = true;
			const auto system = message == WM_SYSKEYUP;
			const auto e = events();
			const auto consumed =
				e && e->on_event(platform::window_key_up_event{static_cast<platform::key>(wparam),
				                                               platform::current_key_state(), system});
			return consumed ? 0 : DefWindowProcW(_hwnd, message, wparam, lparam);
		}
		case WM_CHAR:
			handled = true;
			handle_char(static_cast<wchar_t>(wparam));
			return 0;
		case WM_SYSCHAR:
			handled = true;
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		default: return 0;
		}
	}

	LRESULT win_window::handle_pointer_message(const UINT message, const WPARAM wparam, const LPARAM lparam,
	                                           bool& handled)
	{
		switch (message)
		{
		case WM_MOUSEMOVE:
			handled = true;
			track_mouse_leave(_hwnd);
			if (auto e = events())
				e->on_event(platform::window_pointer_event{platform::pointer_action::move,
				                                           platform::pointer_button::left,
				                                           {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
				                                           pointer_keys(message, wparam)});
			return 0;
		case WM_MOUSELEAVE:
			handled = true;
			if (auto e = events())
				e->on_event(platform::window_pointer_event{platform::pointer_action::leave});
			return 0;
		case WM_LBUTTONDOWN:
		case WM_MBUTTONDOWN:
		case WM_RBUTTONDOWN:
		case WM_XBUTTONDOWN:
			handled = true;
			if (const auto button = button_for(message, wparam))
			{
				if (auto e = events())
					e->on_event(platform::window_pointer_event{platform::pointer_action::down, *button,
					                                           {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
					                                           pointer_keys(message, wparam)});
			}
			return message == WM_XBUTTONDOWN ? TRUE : 0;
		case WM_LBUTTONUP:
		case WM_MBUTTONUP:
		case WM_RBUTTONUP:
		case WM_XBUTTONUP:
			handled = true;
			if (const auto button = button_for(message, wparam); button && events())
				events()->on_event(platform::window_pointer_event{platform::pointer_action::up, *button,
				                                                  {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
				                                                  pointer_keys(message, wparam)});
			// Let DefWindowProc synthesize WM_CONTEXTMENU for a mouse right-button release.
			if (message == WM_RBUTTONUP) return DefWindowProcW(_hwnd, message, wparam, lparam);
			return message == WM_XBUTTONUP ? TRUE : 0;
		case WM_LBUTTONDBLCLK:
		case WM_MBUTTONDBLCLK:
		case WM_RBUTTONDBLCLK:
		case WM_XBUTTONDBLCLK:
			handled = true;
			if (const auto button = button_for(message, wparam))
			{
				const auto extra = static_cast<ULONG_PTR>(GetMessageExtraInfo());
				const auto touch = (extra & 0xffffff00u) == 0xff515700u && (extra & 0x80u) != 0;
				if (touch)
				{
					if (auto e = events(); e && e->on_event(platform::gesture_event{platform::double_tap_gesture{
													{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}}}))
						return 0;
				}
				if (auto e = events())
					e->on_event(platform::window_pointer_event{platform::pointer_action::double_click, *button,
					                                           {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
					                                           pointer_keys(message, wparam)});
			}
			return message == WM_XBUTTONDBLCLK ? TRUE : 0;
		case WM_MOUSEWHEEL:
		case WM_MOUSEHWHEEL:
		case wm_pointer_wheel:
		case wm_pointer_hwheel:
		{
			handled = true;
			POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
			ScreenToClient(_hwnd, &point);
			const auto axis = message == WM_MOUSEHWHEEL || message == wm_pointer_hwheel
			                      ? platform::wheel_axis::horizontal
			                      : platform::wheel_axis::vertical;
			const auto delta = static_cast<short>(HIWORD(wparam));
			const auto e = events();
			if (e && e->on_event(platform::window_wheel_event{{point.x, point.y},
			                                                  delta,
			                                                  axis,
			                                                  pointer_keys(message, wparam)}))
				return 0;
			if (axis == platform::wheel_axis::vertical && GetParent(_hwnd))
				return SendMessageW(GetParent(_hwnd), message, wparam, lparam);
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		}
		default: return 0;
		}
	}

	LRESULT win_window::handle_system_message(const UINT message, const WPARAM wparam, const LPARAM lparam,
	                                          bool& handled)
	{
		switch (message)
		{
		case WM_WTSSESSION_CHANGE:
			handled = true;
			if (_options.kind() == platform::window_kind::app && wparam == WTS_SESSION_LOCK)
				send_system_event(platform::os_event_type::screen_locked);
			else if (_options.kind() == platform::window_kind::app && wparam == WTS_SESSION_UNLOCK)
				send_system_event(platform::os_event_type::screen_unlocked);
			return 0;
		case WM_POWERBROADCAST:
			handled = true;
			if (_options.kind() == platform::window_kind::app)
			{
				if (wparam == PBT_APMSUSPEND) send_system_event(platform::os_event_type::system_suspending);
				else if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND)
					send_system_event(platform::os_event_type::system_resumed);
			}
			return TRUE;
		case WM_QUERYENDSESSION:
			if (_options.kind() == platform::window_kind::app)
			{
				handled = true;
				send_system_event(platform::os_event_type::session_ending);
				if (lparam & ENDSESSION_CRITICAL) return TRUE;
				const auto app = active_app();
				return !app || app->can_exit();
			}
			return 0;
		case WM_ENDSESSION:
			handled = true;
			if (_options.kind() == platform::window_kind::app && wparam)
			{
				send_system_event(platform::os_event_type::session_ending);
				platform::detail::set_closing(true);
				platform::detail::event_exit.set();
				platform::detail::process_closing();
				platform::close_log();
			}
			return 0;
		case WM_SETTINGCHANGE:
			handled = true;
			if (_options.kind() == platform::window_kind::app)
			{
				number_format_invalid = true;
				send_system_event(platform::os_event_type::options_changed);
			}
			return 0;
		case WM_DEVICECHANGE:
			handled = true;
			if (_options.kind() == platform::window_kind::app && wparam == DBT_DEVNODES_CHANGED)
				send_system_event(platform::os_event_type::system_device_change);
			return 1;
		default: return 0;
		}
	}

	LRESULT win_window::handle_ime_composition(const LPARAM lparam)
	{
		const auto e = events();
		if (!e) return DefWindowProcW(_hwnd, WM_IME_COMPOSITION, 0, lparam);
		if (lparam == 0)
		{
			e->on_event(platform::window_text_editing_event{{}, 0, 0});
			return 0;
		}
		const auto himc = ImmGetContext(_hwnd);
		if (!himc) return DefWindowProcW(_hwnd, WM_IME_COMPOSITION, 0, lparam);

		const auto read_wide = [&](const DWORD index) -> std::wstring
		{
			const auto bytes = ImmGetCompositionStringW(himc, index, nullptr, 0);
			if (bytes <= 0) return {};
			std::wstring wide(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
			const auto read = ImmGetCompositionStringW(himc, index, wide.data(), static_cast<DWORD>(bytes));
			if (read <= 0) return {};
			wide.resize(static_cast<size_t>(read) / sizeof(wchar_t));
			return wide;
		};

		bool handled = false;
		if (lparam & GCS_RESULTSTR)
		{
			e->on_event(platform::window_text_editing_event{{}, 0, 0});
			if (const auto wide = read_wide(GCS_RESULTSTR); !wide.empty())
			{
				const auto utf8 = platform::utf16_to_utf8(wide);
				if (!utf8.empty()) e->on_event(platform::window_text_event{utf8});
			}
			handled = true;
		}
		if (lparam & GCS_COMPSTR)
		{
			const auto wide = read_wide(GCS_COMPSTR);
			const auto utf8 = wide.empty() ? std::string{} : platform::utf16_to_utf8(wide);
			int start = 0;
			int length = 0;
			if (!wide.empty())
			{
				const auto utf16_to_cp = [&](const LONG u16) -> int
				{
					int cp = 0;
					const auto limit = std::min(wide.size(), static_cast<size_t>(std::max<LONG>(0, u16)));
					for (size_t i = 0; i < limit; ++i)
						if (!core::is_trail_surrogate(wide[i])) ++cp;
					return cp;
				};
				if (const auto cursor_pos = ImmGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0); cursor_pos >= 0)
					start = utf16_to_cp(cursor_pos);

				const auto attr_bytes = ImmGetCompositionStringW(himc, GCS_COMPATTR, nullptr, 0);
				if (attr_bytes > 0)
				{
					std::vector<uint8_t> attrs(static_cast<size_t>(attr_bytes));
					if (ImmGetCompositionStringW(himc, GCS_COMPATTR, attrs.data(), static_cast<DWORD>(attr_bytes)) > 0)
					{
						size_t target_begin = attrs.size();
						size_t target_end = 0;
						for (size_t i = 0; i < attrs.size(); ++i)
						{
							if (attrs[i] != ATTR_TARGET_CONVERTED && attrs[i] != ATTR_TARGET_NOTCONVERTED) continue;
							if (target_begin == attrs.size()) target_begin = i;
							target_end = i + 1;
						}
						if (target_begin < target_end)
						{
							start = utf16_to_cp(static_cast<LONG>(target_begin));
							length = utf16_to_cp(static_cast<LONG>(target_end)) - start;
						}
					}
				}
			}
			e->on_event(platform::window_text_editing_event{utf8, start, length});
			handled = true;
		}
		ImmReleaseContext(_hwnd, himc);
		return handled ? 0 : DefWindowProcW(_hwnd, WM_IME_COMPOSITION, 0, lparam);
	}

	LRESULT win_window::message(const UINT message, const WPARAM wparam, const LPARAM lparam)
	{
		bool caption_handled = false;
		if (is_drawn_caption() &&
		    (message == WM_NCMOUSEMOVE || message == WM_NCMOUSELEAVE || message == WM_NCLBUTTONDOWN ||
		     message == WM_NCLBUTTONDBLCLK || message == WM_NCLBUTTONUP))
		{
			const auto result = caption_message(message, wparam, lparam, caption_handled);
			if (caption_handled) return result;
			if (message == WM_NCMOUSEMOVE || message == WM_NCMOUSELEAVE)
				return DefWindowProcW(_hwnd, message, wparam, lparam);
		}

		bool handled = false;
		if (const auto r = handle_pointer_message(message, wparam, lparam, handled); handled) return r;
		if (const auto r = handle_keyboard_message(message, wparam, lparam, handled); handled) return r;
		if (const auto r = handle_system_message(message, wparam, lparam, handled); handled) return r;

		switch (message)
		{
		case WM_NCCREATE: return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_CREATE: created(); return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_GETOBJECT:
			if (_accessibility)
			{
				if (const auto res = platform::win_detail::handle_uia_get_object(_hwnd, wparam, lparam, _accessibility,
				                                                                 _uia_bridge);
				    res != 0)
					return res;
			}
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_DESTROY:
			platform::win_detail::detach_uia_bridge(_uia_bridge);
			KillTimer(_hwnd, 0);
			destroyed();
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_NCDESTROY:
		{
			const auto hwnd = _hwnd;
			SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
			_hwnd = nullptr;
			return DefWindowProcW(hwnd, message, wparam, lparam);
		}
		case WM_PAINT: return paint();
		case WM_PRINTCLIENT: return 0;
		case WM_ERASEBKGND: return 1;
		case WM_DISPLAYCHANGE: InvalidateRect(_hwnd, nullptr, FALSE); return 0;
		case WM_SIZE:
		{
			update_region();
			const auto minimized = wparam == SIZE_MINIMIZED;
			if (auto e = events())
				e->on_event(
					platform::window_size_event{{static_cast<int>(LOWORD(lparam)), static_cast<int>(HIWORD(lparam))},
				                                minimized});
			if (!minimized && LOWORD(lparam) != 0 && HIWORD(lparam) != 0)
			{
				InvalidateRect(_hwnd, nullptr, FALSE);
				RedrawWindow(_hwnd, nullptr, nullptr, RDW_ALLCHILDREN | RDW_UPDATENOW);
			}
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		}
		case WM_DPICHANGED: handle_dpi_changed(lparam, wparam); return 0;
		case WM_SETCURSOR:
			if (reinterpret_cast<HWND>(wparam) == _hwnd && LOWORD(lparam) == HTCLIENT)
			{
				SetCursor(_cursor);
				return TRUE;
			}
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_MOUSEACTIVATE:
			if (_options.menu() || !_options.can_focus() || _options.layered() || _options.offscreen)
				return MA_NOACTIVATE;
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_ACTIVATE:
		{
			const auto result = DefWindowProcW(_hwnd, message, wparam, lparam);
			if (auto e = events())
				e->on_event(platform::window_activated_event{wparam == WA_ACTIVE || wparam == WA_CLICKACTIVE});
			return result;
		}
		case WM_SETFOCUS:
			if (auto e = events()) e->on_event(platform::window_focus_event{true});
			return 0;
		case WM_KILLFOCUS:
			if (_ime_caret) DestroyCaret();
			_ime_caret = false;
			_zoom_distance = 0;
			if (auto e = events()) e->on_event(platform::window_focus_event{false});
			return 0;
		case WM_CLOSE:
			if (auto e = events()) e->on_event(platform::window_close_event{});
			return 0;
		case WM_CONTEXTMENU:
		{
			const auto from_keyboard = lparam == static_cast<LPARAM>(-1);
			if (auto e = events())
			{
				if (from_keyboard) e->on_event(platform::window_context_menu_event{{-1, -1}, true});
				else
					e->on_event(
						platform::window_context_menu_event{{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, false});
			}
			return 0;
		}
		case WM_CANCELMODE:
			if (auto e = events()) e->on_event(platform::window_cancel_mode_event{});
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_CAPTURECHANGED:
			// lParam names the window taking the pointer. One this window did not give up itself - to the system,
			// to another window, to a drag and drop - ends the drag it was holding the pointer for.
			if (_capturing && reinterpret_cast<HWND>(lparam) != _hwnd)
			{
				_capturing = false;
				if (auto e = events()) e->on_event(platform::window_cancel_mode_event{});
			}
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_GESTURENOTIFY:
			if (_options.kind() == platform::window_kind::app || _options.kind() == platform::window_kind::dialog)
				return DefWindowProcW(_hwnd, message, wparam, lparam);
			{
				constexpr auto wanted = GC_PAN_WITH_SINGLE_FINGER_VERTICALLY | GC_PAN_WITH_SINGLE_FINGER_HORIZONTALLY;
				GESTURECONFIG config[] = {{GID_PAN, wanted, 0}, {GID_ZOOM, GC_ZOOM, 0}};
				SetGestureConfig(_hwnd, 0, std::size(config), config, sizeof(GESTURECONFIG));
				return DefWindowProcW(_hwnd, message, wparam, lparam);
			}
		case WM_GESTURE:
			if (_options.kind() == platform::window_kind::app || _options.kind() == platform::window_kind::dialog)
				return DefWindowProcW(_hwnd, message, wparam, lparam);
			handle_gesture(lparam);
			return 0;
		case WM_TIMER:
			if (_options.kind() == platform::window_kind::app && wparam == platform_activity_timer_id)
			{
				dispatch_frame_tick_if_due();
				return 0;
			}
			if (auto e = events()) e->on_event(platform::window_timer_event{static_cast<uint32_t>(wparam)});
			return 0;
		case WM_NCHITTEST: return nonclient_hit(lparam);
		case WM_NCACTIVATE:
			if (is_drawn_caption()) return DefWindowProcW(_hwnd, message, wparam, static_cast<LPARAM>(-1));
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case WM_NCCALCSIZE: return handle_nc_calc_size(wparam, lparam);
		case WM_NCPAINT:
			if (is_drawn_caption() && !_composition) return 0;
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		case wm_ncuah_draw_caption:
		case wm_ncuah_draw_frame:
			if (is_drawn_caption()) return 0;
			break;
		case WM_DWMCOMPOSITIONCHANGED:
			if (is_drawn_caption()) update_composition();
			return 0;
		case WM_GETMINMAXINFO:
			if (const auto r = handle_get_min_max_info(lparam, handled); handled) return r;
			break;
		case WM_IME_SETCONTEXT:
			// Suppress Windows' floating composition popup because ui::edit and ui::doc_view paint preedit inline.
			return DefWindowProcW(_hwnd, message, wparam, lparam & ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW));
		case WM_IME_COMPOSITION: return handle_ime_composition(lparam);
		case WM_IME_ENDCOMPOSITION:
			if (const auto e = events()) e->on_event(platform::window_text_editing_event{{}, 0, 0});
			return DefWindowProcW(_hwnd, message, wparam, lparam);
		default: break;
		}
		return DefWindowProcW(_hwnd, message, wparam, lparam);
	}

	std::optional<platform::pointer_button> win_window::button_for(const UINT message, const WPARAM wparam)
	{
		switch (message)
		{
		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_LBUTTONDBLCLK: return platform::pointer_button::left;
		case WM_MBUTTONDOWN:
		case WM_MBUTTONUP:
		case WM_MBUTTONDBLCLK: return platform::pointer_button::middle;
		case WM_RBUTTONDOWN:
		case WM_RBUTTONUP:
		case WM_RBUTTONDBLCLK: return platform::pointer_button::right;
		case WM_XBUTTONDOWN:
		case WM_XBUTTONUP:
		case WM_XBUTTONDBLCLK:
			return GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? platform::pointer_button::x1 : platform::pointer_button::x2;
		default: return std::nullopt;
		}
	}

	STDMETHODIMP win_window::QueryInterface(REFIID iid, void** object) noexcept
	{
		if (!object) return E_POINTER;
		if (iid == IID_IUnknown || iid == IID_IDropTarget)
		{
			*object = static_cast<IDropTarget*>(this);
			return S_OK;
		}
		*object = nullptr;
		return E_NOINTERFACE;
	}

	void set_drop_effect(const platform::drop_effect effect, DWORD* result)
	{
		if (!result) return;
		switch (effect)
		{
		case platform::drop_effect::copy: *result = DROPEFFECT_COPY; break;
		case platform::drop_effect::move: *result = DROPEFFECT_MOVE; break;
		case platform::drop_effect::link: *result = DROPEFFECT_LINK; break;
		default: *result = DROPEFFECT_NONE; break;
		}
	}

	core::pointi drop_location(const HWND hwnd, const POINTL& point)
	{
		POINT p{point.x, point.y};
		ScreenToClient(hwnd, &p);
		return {p.x, p.y};
	}

	STDMETHODIMP win_window::DragEnter(IDataObject* object, DWORD state, POINTL point, DWORD* effect)
	{
		_drag_data = object;
		return DragOver(state, point, effect);
	}

	STDMETHODIMP win_window::DragOver(DWORD state, POINTL point, DWORD* effect)
	{
		if (auto e = events())
		{
			data_object_client data(_drag_data.Get());
			set_drop_effect(e->drag_over(data, drop_keys(state), drop_location(_hwnd, point)), effect);
		}
		else if (effect) *effect = DROPEFFECT_NONE;
		return S_OK;
	}

	STDMETHODIMP win_window::DragLeave()
	{
		_drag_data.Reset();
		if (auto e = events()) e->on_event(platform::window_drag_leave_event{});
		return S_OK;
	}

	STDMETHODIMP win_window::Drop(IDataObject* object, DWORD state, POINTL point, DWORD* effect)
	{
		_drag_data.Reset();
		if (auto e = events())
		{
			data_object_client data(object);
			set_drop_effect(e->drag_drop(data, drop_keys(state), drop_location(_hwnd, point)), effect);
		}
		else if (effect) *effect = DROPEFFECT_NONE;
		return S_OK;
	}
	platform::native_window_handle win_window::native_handle() const
	{
		return {platform::native_window_kind::win32, _hwnd};
	}
	platform::window_kind win_window::kind() const
	{
		return _options.kind();
	}
	platform::window* win_window::root()
	{
		return root_window();
	}

	void win_window::destroy()
	{
		// What hears the window go may let go of it there, which then lasts until this returns.
		const platform::dispatch_scope dispatching;
		if (_hwnd) DestroyWindow(_hwnd);
	}

	core::recti win_window::bounds() const
	{
		RECT r{};
		if (!_hwnd) return {};
		if (is_child())
		{
			GetWindowRect(_hwnd, &r);
			const auto parent = GetParent(_hwnd);
			if (parent) MapWindowPoints(HWND_DESKTOP, parent, reinterpret_cast<POINT*>(&r), 2);
		}
		else GetWindowRect(_hwnd, &r);
		return rect_from(r);
	}

	void win_window::set_bounds(const core::recti value, const bool visible)
	{
		if (!_hwnd) return;
		const auto old = bounds();
		const auto was_visible = is_visible();
		if (old == value && was_visible == visible) return;
		const auto offscreen = _options.offscreen && !is_child();
		const auto insert_after = offscreen ? HWND_BOTTOM : nullptr;
		UINT flags = SWP_NOACTIVATE;
		if (!offscreen) flags |= SWP_NOZORDER;
		if (old.width() != value.width() || old.height() != value.height()) flags |= SWP_NOCOPYBITS;
		if (was_visible != visible) flags |= visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
		SetWindowPos(_hwnd, insert_after, value.left, value.top, value.width(), value.height(), flags);
	}

	core::sizei win_window::client_extent() const
	{
		RECT r{};
		if (_hwnd) GetClientRect(_hwnd, &r);
		return {r.right - r.left, r.bottom - r.top};
	}

	void win_window::show(const bool show_window)
	{
		if (!_hwnd) return;
		if (!show_window)
		{
			ShowWindow(_hwnd, SW_HIDE);
			return;
		}
		if (_options.offscreen && !is_child())
		{
			ShowWindow(_hwnd, SW_SHOWNOACTIVATE);
			UpdateWindow(_hwnd);
			return;
		}
		ShowWindow(_hwnd, _options.maximized() ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE);
	}

	bool win_window::is_visible() const
	{
		return _hwnd && IsWindowVisible(_hwnd) != FALSE;
	}

	void win_window::enable(const bool enable_window)
	{
		if (enable_window)
		{
			if (_disable_count) --_disable_count;
		}
		else ++_disable_count;
		sync_enabled();
	}

	bool win_window::is_enabled() const
	{
		return _disable_count == 0 && _hwnd && IsWindowEnabled(_hwnd) != FALSE;
	}

	void win_window::set_title(const std::string_view text)
	{
		if (_hwnd)
		{
			const auto wide = core::utf8_to_utf16(text);
			SetWindowTextW(_hwnd, wide.c_str());
		}
	}

	std::string win_window::title() const
	{
		if (!_hwnd) return {};
		const auto length = GetWindowTextLengthW(_hwnd);
		std::wstring value(static_cast<size_t>(length) + 1, L'\0');
		GetWindowTextW(_hwnd, value.data(), length + 1);
		value.resize(static_cast<size_t>(length));
		return core::utf16_to_utf8(value);
	}

	void win_window::focus()
	{
		if (_hwnd && !_options.offscreen) SetFocus(_hwnd);
	}
	bool win_window::has_focus() const
	{
		return _hwnd && GetFocus() == _hwnd;
	}

	void win_window::capture(const bool capture_window)
	{
		if (!_hwnd) return;
		// Cleared before ReleaseCapture, so the WM_CAPTURECHANGED it sends is known to be the window's own doing.
		_capturing = capture_window;
		if (capture_window) SetCapture(_hwnd);
		else if (GetCapture() == _hwnd) ReleaseCapture();
	}

	void win_window::set_cursor(const platform::cursor cursor)
	{
		_cursor = cursor_for(cursor);
		SetCursor(_cursor);
	}

	core::pointi win_window::cursor_location() const
	{
		POINT point{};
		if (GetCursorPos(&point) && _hwnd) ScreenToClient(_hwnd, &point);
		return {point.x, point.y};
	}

	core::pointi win_window::client_to_screen(const core::pointi point) const
	{
		POINT p{point.x, point.y};
		if (_hwnd) ClientToScreen(_hwnd, &p);
		return {p.x, p.y};
	}

	core::pointi win_window::screen_to_client(const core::pointi point) const
	{
		POINT p{point.x, point.y};
		if (_hwnd) ScreenToClient(_hwnd, &p);
		return {p.x, p.y};
	}

	double win_window::scale() const
	{
		return _scale;
	}

	void win_window::set_resize_scale(const double scale)
	{
		_resize_scale = scale;
	}

	void win_window::invalidate(const core::recti value)
	{
		if (!_hwnd) return;
		if (value.is_empty()) InvalidateRect(_hwnd, nullptr, FALSE);
		else
		{
			const auto r = rect_to(value);
			InvalidateRect(_hwnd, &r, FALSE);
		}
	}

	void win_window::update_now()
	{
		if (_hwnd) RedrawWindow(_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
	}

	void win_window::scroll(const int dx, const int dy, const core::recti value)
	{
		if (!_hwnd) return;
		const auto r = rect_to(value);
		ScrollWindowEx(_hwnd, dx, dy, value.is_empty() ? nullptr : &r, nullptr, nullptr, nullptr,
		               SW_INVALIDATE | SW_ERASE);
	}

	void win_window::start_timer(const uint32_t id, const std::chrono::milliseconds interval)
	{
		if (_hwnd) SetTimer(_hwnd, id, platform::detail::backend_ms(interval), nullptr);
	}

	void win_window::stop_timer(const uint32_t id)
	{
		if (_hwnd) KillTimer(_hwnd, id);
	}

	bool win_window::is_minimized() const
	{
		return _hwnd && IsIconic(_hwnd) != FALSE;
	}
	bool win_window::is_maximized() const
	{
		return _hwnd && IsZoomed(_hwnd) != FALSE;
	}

	bool win_window::is_occluded() const
	{
		if (_options.offscreen && !is_child()) return !_hwnd || IsIconic(_hwnd) != FALSE;
		if (!_hwnd || !IsWindowVisible(_hwnd) || IsIconic(_hwnd)) return true;
		// Cloaked by the shell - on another virtual desktop - it is out of sight. Cloaked by the application, it is an
		// offscreen window, or inside one, and paints for whoever captures it.
		DWORD cloaked = 0;
		return SUCCEEDED(DwmGetWindowAttribute(_hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0 &&
		       (cloaked & DWM_CLOAKED_APP) == 0;
	}

	void win_window::sys_command(const platform::sys_command_type command)
	{
		if (!_hwnd) return;
		UINT value = 0;
		switch (command)
		{
		case platform::sys_command_type::minimize: value = SC_MINIMIZE; break;
		case platform::sys_command_type::maximize: value = SC_MAXIMIZE; break;
		case platform::sys_command_type::restore: value = SC_RESTORE; break;
		case platform::sys_command_type::activate:
		{
			if (IsIconic(_hwnd)) ShowWindow(_hwnd, SW_RESTORE);
			else ShowWindow(_hwnd, SW_SHOW);
			const auto popup = GetLastActivePopup(_hwnd);
			const auto target = popup && IsWindowVisible(popup) ? popup : _hwnd;
			if (!SetForegroundWindow(target))
			{
				core::log("window", "Windows declined foreground activation");
				FLASHWINFO flash{sizeof(FLASHWINFO), _hwnd, FLASHW_TRAY, 3, 0};
				FlashWindowEx(&flash);
			}
			return;
		}
		}
		if (value) PostMessageW(_hwnd, WM_SYSCOMMAND, value, 0);
	}

	void win_window::full_screen(const bool full)
	{
		if (!_hwnd || is_child() || full == _full_screen) return;
		_full_screen = full;
		if (full)
		{
			_restore_style = GetWindowLongPtrW(_hwnd, GWL_STYLE);
			_restore_ex_style = GetWindowLongPtrW(_hwnd, GWL_EXSTYLE);
			_restore_placement.length = sizeof(_restore_placement);
			GetWindowPlacement(_hwnd, &_restore_placement);
			const auto style = static_cast<DWORD>(_restore_style) & ~(WS_CAPTION | WS_THICKFRAME);
			const auto ex_style = static_cast<DWORD>(_restore_ex_style) &
			                      ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
			SetWindowLongPtrW(_hwnd, GWL_STYLE, style);
			SetWindowLongPtrW(_hwnd, GWL_EXSTYLE, ex_style);

			const auto area = monitor_rect(bounds(), false);
			const auto monitor = monitor_rect(area, false);
			const auto work = monitor_rect(area, true);
			auto placement = _restore_placement;
			placement.showCmd = SW_SHOWNORMAL;
			placement.rcNormalPosition = rect_to(platform::screen_to_placement(area, monitor, work));
			SetWindowPlacement(_hwnd, &placement);
			SetWindowPos(_hwnd, nullptr, area.left, area.top, area.width(), area.height(),
			             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		}
		else
		{
			SetWindowLongPtrW(_hwnd, GWL_STYLE, _restore_style);
			SetWindowLongPtrW(_hwnd, GWL_EXSTYLE, _restore_ex_style);
			SetWindowPlacement(_hwnd, &_restore_placement);
			SetWindowPos(_hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
		}
		reset_mouse_move_baseline();
		update_composition();
	}

	bool win_window::is_full_screen() const
	{
		return _full_screen;
	}
	bool win_window::presents_caption_button() const
	{
		if (!is_drawn_caption() || !_hwnd) return false;
		const auto style = static_cast<uint32_t>(GetWindowLongPtrW(_hwnd, GWL_STYLE));
		return platform::presents_maximize_caption_button(::windows_release(), style);
	}

	void win_window::set_text_input(const bool active, const core::recti caret)
	{
		if (!_hwnd) return;
		if (!active || caret.is_empty())
		{
			if (_ime_caret) DestroyCaret();
			_ime_caret = false;
			return;
		}
		if (!_ime_caret && GetFocus() == _hwnd)
		{
			_ime_caret = CreateCaret(_hwnd, nullptr, std::max(1, caret.width()), std::max(1, caret.height())) != FALSE;
		}
		if (_ime_caret) SetCaretPos(caret.left, caret.top);
		if (const auto context = ImmGetContext(_hwnd))
		{
			COMPOSITIONFORM composition{};
			composition.dwStyle = CFS_POINT;
			composition.ptCurrentPos = {caret.left, caret.top};
			ImmSetCompositionWindow(context, &composition);
			CANDIDATEFORM candidate{};
			candidate.dwIndex = 0;
			candidate.dwStyle = CFS_CANDIDATEPOS;
			candidate.ptCurrentPos = {caret.left, caret.bottom};
			ImmSetCandidateWindow(context, &candidate);
			ImmReleaseContext(_hwnd, context);
		}
	}

	void win_window::save_placement(const platform::setting_file_ptr& store, const std::string_view name)
	{
		if (!store || !_hwnd || is_child()) return;
		WINDOWPLACEMENT placement{sizeof(placement)};
		if (GetWindowPlacement(_hwnd, &placement))
		{
			store->write({}, name, std::span(reinterpret_cast<const uint8_t*>(&placement), sizeof(placement)));
		}
	}

	bool win_window::is_hidden_from_desktop() const
	{
		if (!_hwnd) return false;
		const auto root = is_child() ? GetAncestor(_hwnd, GA_ROOT) : _hwnd;
		DWORD cloaked = 0;
		// Cloaked by the application, as an offscreen window is; one the shell cloaks is on another virtual desktop.
		return root && SUCCEEDED(DwmGetWindowAttribute(root, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
		       (cloaked & DWM_CLOAKED_APP) != 0 && GetForegroundWindow() != root;
	}

	platform::window_placement win_window::placement() const
	{
		WINDOWPLACEMENT native{sizeof(native)};
		if (!_hwnd || is_child() || !GetWindowPlacement(_hwnd, &native)) return {bounds(), is_maximized()};
		// Full screen, the window returns to the placement it had before it went full screen.
		const auto& source = _full_screen ? _restore_placement : native;
		auto normal = rect_from(source.rcNormalPosition);
		// Workspace coordinates - the work area's, not the monitor's - for any window but a tool window.
		if ((GetWindowLongPtrW(_hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0)
		{
			const auto monitor = MonitorFromRect(&source.rcNormalPosition, MONITOR_DEFAULTTONEAREST);
			MONITORINFO info{sizeof(info)};
			if (monitor && GetMonitorInfoW(monitor, &info))
				normal = platform::placement_to_screen(normal, rect_from(info.rcMonitor), rect_from(info.rcWork));
		}
		const auto maximized = _full_screen ? source.showCmd == SW_SHOWMAXIMIZED : IsZoomed(_hwnd) != FALSE;
		return {normal, maximized};
	}

	void win_window::set_dark_caption(const bool dark)
	{
		if (!_hwnd || is_child()) return;
		// DWMWA_USE_IMMERSIVE_DARK_MODE, which Windows 10 before 20H1 numbers 19 and later builds 20; neither is in a
		// Windows 7 target's headers.
		constexpr DWORD immersive_dark_mode = 20;
		constexpr DWORD immersive_dark_mode_before_20h1 = 19;
		const BOOL value = dark ? TRUE : FALSE;
		if (FAILED(DwmSetWindowAttribute(_hwnd, immersive_dark_mode, &value, sizeof(value))))
			DwmSetWindowAttribute(_hwnd, immersive_dark_mode_before_20h1, &value, sizeof(value));
		// The title bar keeps the colours it was drawn in until it is drawn again, and what it frames, drawn for the
		// same theme, is drawn again with it.
		RedrawWindow(_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
	}

	bool win_window::post_key(const platform::key k, const bool down, const bool repeat)
	{
		const auto code = std::to_underlying(k);
		if (!_hwnd || code == 0 || code > 0xff) return false;
		const auto vk = static_cast<UINT>(code);
		const auto is_alt = vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
		if (is_alt) _posted_alt = down;
		// With Alt held every key is a system key, as F10 is alone; the context bit says Alt is down.
		const auto system = is_alt || _posted_alt || vk == VK_F10;
		const auto message = down ? (system ? WM_SYSKEYDOWN : WM_KEYDOWN) : (system ? WM_SYSKEYUP : WM_KEYUP);
		const auto extended = (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE ||
		                      vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS ||
		                      vk == VK_DIVIDE || vk == VK_NUMLOCK || vk == VK_SNAPSHOT;
		auto flags = LPARAM{1} | static_cast<LPARAM>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff) << 16;
		if (extended) flags |= LPARAM{1} << 24;
		if (_posted_alt) flags |= LPARAM{1} << 29;
		// Bit 30 is the key's state before the message - down for a repeat or a release - and bit 31 a release.
		if (!down || repeat) flags |= LPARAM{1} << 30;
		if (!down) flags |= LPARAM{1} << 31;
		return PostMessageW(_hwnd, message, vk, flags) != FALSE;
	}

	bool win_window::post_pointer(const platform::pointer_action action, const platform::pointer_button button,
	                              const core::pointi loc)
	{
		if (!_hwnd) return false;
		WPARAM held = 0;
		UINT down = WM_LBUTTONDOWN;
		UINT up = WM_LBUTTONUP;
		WPARAM extra = 0;
		switch (button)
		{
		case platform::pointer_button::left: held = MK_LBUTTON; break;
		case platform::pointer_button::middle:
			held = MK_MBUTTON;
			down = WM_MBUTTONDOWN;
			up = WM_MBUTTONUP;
			break;
		case platform::pointer_button::right:
			held = MK_RBUTTON;
			down = WM_RBUTTONDOWN;
			up = WM_RBUTTONUP;
			break;
		case platform::pointer_button::x1:
		case platform::pointer_button::x2:
			held = button == platform::pointer_button::x1 ? MK_XBUTTON1 : MK_XBUTTON2;
			down = WM_XBUTTONDOWN;
			up = WM_XBUTTONUP;
			extra = static_cast<WPARAM>(button == platform::pointer_button::x1 ? XBUTTON1 : XBUTTON2) << 16;
			break;
		}

		UINT message = WM_MOUSEMOVE;
		if (action == platform::pointer_action::leave)
		{
			_posted_buttons = 0;
			return PostMessageW(_hwnd, WM_MOUSELEAVE, 0, 0) != FALSE;
		}
		if (action == platform::pointer_action::down || action == platform::pointer_action::double_click)
		{
			_posted_buttons |= held;
			message = down;
			// The system sends a button's second quick press as its double-click message instead of a press.
			if (action == platform::pointer_action::double_click)
			{
				message = down == WM_LBUTTONDOWN   ? WM_LBUTTONDBLCLK
				          : down == WM_MBUTTONDOWN ? WM_MBUTTONDBLCLK
				          : down == WM_RBUTTONDOWN ? WM_RBUTTONDBLCLK
				                                   : WM_XBUTTONDBLCLK;
			}
		}
		else if (action == platform::pointer_action::up)
		{
			_posted_buttons &= ~held;
			message = up;
		}
		else extra = 0;
		const auto lparam = MAKELPARAM(static_cast<WORD>(static_cast<short>(loc.x)),
		                               static_cast<WORD>(static_cast<short>(loc.y)));
		return PostMessageW(_hwnd, message, _posted_buttons | extra, lparam) != FALSE;
	}

	bool win_window::post_focus(const bool focused)
	{
		return _hwnd && PostMessageW(_hwnd, focused ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0) != FALSE;
	}

	platform::app* active_app()
	{
		return ::g_platform_app;
	}

	LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
	{
		const platform::dispatch_scope dispatching;
		if (message == WM_NCCREATE)
		{
			const auto create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
			if (create && create->lpCreateParams)
			{
				auto* window = static_cast<win_window*>(create->lpCreateParams);
				SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
				window->_hwnd = hwnd;
			}
		}
		auto* window = reinterpret_cast<win_window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (window) return window->message(message, wparam, lparam);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}

	bool register_window_class(const wchar_t* name, const HICON icon)
	{
		resources.init();
		const auto instance = get_resource_instance ? get_resource_instance : GetModuleHandleW(nullptr);
		WNDCLASSEXW klass{sizeof(klass)};
		klass.style = CS_DBLCLKS;
		klass.lpfnWndProc = window_proc;
		klass.hInstance = instance;
		klass.hIcon = icon;
		klass.hCursor = resources.normal;
		klass.lpszClassName = name;
		if (RegisterClassExW(&klass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
		return true;
	}

	HWND parent_handle(const platform::window_options& options)
	{
		if (!options.parent) return nullptr;
		return options.parent->native_handle().as<HWND>(platform::native_window_kind::win32);
	}

	std::wstring app_window_class_name(const bool app_class)
	{
		std::wstring prefix = app_class ? L"LIBDESKTOP_MAIN" : L"LIBDESKTOP_FRAME";
		const auto stem = core::app_file_stem();
		if (stem.empty()) return prefix;

		std::string suffix;
		suffix.reserve(stem.size());
		for (const unsigned char c : stem)
		{
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
				suffix.push_back(static_cast<char>(c));
		}

		if (suffix.empty()) return prefix;
		return prefix + L"_" + core::utf8_to_utf16(suffix);
	}

	bool create_native(win_window& window)
	{
		resources.init();
		const auto kind = window._options.kind();
		const auto app_class = kind == platform::window_kind::app;
		const auto class_name = app_window_class_name(app_class);
		if (!register_window_class(class_name.c_str(), app_class ? resources.app_icon_32 : nullptr)) return false;

		DWORD style = 0;
		DWORD ex_style = 0;
		std::visit(core::overloaded{
					   [&](const platform::app_window_spec& s)
		{
			style = WS_CAPTION | WS_OVERLAPPED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_SYSMENU;
			if (s.resizable) style |= WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
			ex_style = WS_EX_WINDOWEDGE | WS_EX_APPWINDOW;
		},
					   [&](const platform::dialog_window_spec& s)
		{
			style = WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_POPUP;
			if (!s.can_focus || s.layered) ex_style |= WS_EX_NOACTIVATE;
			if (s.layered) ex_style |= WS_EX_LAYERED;
		},
					   [&](const platform::presentation_window_spec&)
		{
			// Never the foreground window, and no taskbar button: it shows what the application's window shows.
			style = WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_POPUP;
			ex_style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
		},
					   [&](const platform::popup_window_spec& s)
		{
			style = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
			if (s.can_focus && !s.menu) style |= WS_TABSTOP;
			if (s.menu || !s.can_focus || s.layered) ex_style |= WS_EX_NOACTIVATE;
			if (s.layered) ex_style |= WS_EX_LAYERED;
		},
					   [&](const platform::child_window_spec& s)
		{
			style = (!s.layered ? WS_CHILD : WS_POPUP) | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
			if (s.can_focus) style |= WS_TABSTOP;
			if (!s.can_focus || s.layered) ex_style |= WS_EX_NOACTIVATE;
			if (s.layered) ex_style |= WS_EX_LAYERED;
		},
				   },
		           window._options.spec);

		if (window._options.offscreen) ex_style = (ex_style & ~WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

		const auto parent = parent_handle(window._options);
		const auto bounds = window._options.bounds;
		const auto has_client_size = bounds.is_empty() && !window._options.client_size.is_empty();
		int x = bounds.left;
		int y = bounds.top;
		int cx = bounds.width();
		int cy = bounds.height();
		if (bounds.is_empty())
		{
			if (kind == platform::window_kind::child)
			{
				x = 0;
				y = 0;
				cx = 0;
				cy = 0;
			}
			else
			{
				x = CW_USEDEFAULT;
				y = CW_USEDEFAULT;
				cx = CW_USEDEFAULT;
				cy = CW_USEDEFAULT;
			}
			if (has_client_size)
			{
				const auto size = window_size_for_client(window._options.client_size, style, ex_style,
				                                         window_dpi(nullptr));
				cx = size.cx;
				cy = size.cy;
			}
		}
		const auto instance = get_resource_instance ? get_resource_instance : GetModuleHandleW(nullptr);
		const auto title = core::utf8_to_utf16(window._options.title);
		const auto created = CreateWindowExW(ex_style, class_name.c_str(), title.c_str(), style, x, y, cx, cy, parent,
		                                     nullptr, instance, &window);
		if (!created) return false;
		// Cloaked before it is ever shown: the shell never shows an offscreen window, while it paints, is composed and
		// is captured as a window on the desktop is - which a window put beyond every monitor is not.
		if (window._options.offscreen && kind != platform::window_kind::child)
		{
			const BOOL cloak = TRUE;
			DwmSetWindowAttribute(created, DWMWA_CLOAK, &cloak, sizeof(cloak));
		}
		if (has_client_size)
		{
			const auto size = window_size_for_client(window._options.client_size, style, ex_style, window_dpi(created));
			RECT current{};
			if (GetWindowRect(created, &current) &&
			    (current.right - current.left != size.cx || current.bottom - current.top != size.cy))
			{
				int left = current.left;
				int top = current.top;
				if (kind == platform::window_kind::child && parent)
				{
					POINT point{left, top};
					ScreenToClient(parent, &point);
					left = point.x;
					top = point.y;
				}
				const auto insert_after = window._options.offscreen ? HWND_BOTTOM : nullptr;
				UINT flags = SWP_NOACTIVATE | SWP_NOCOPYBITS;
				if (!window._options.offscreen) flags |= SWP_NOZORDER;
				SetWindowPos(created, insert_after, left, top, size.cx, size.cy, flags);
			}
		}
		if (window._accepts_drops && FAILED(RegisterDragDrop(created, &window))) window._accepts_drops = false;
		if (app_class) app_windows.push_back(created);
		window.show(window._options.offscreen ? true : window._options.visible);
		return true;
	}

	void show_native_app_windows()
	{
		std::erase_if(app_windows, [](const HWND hwnd) { return !IsWindow(hwnd); });
		for (const auto hwnd : app_windows)
		{
			auto* const window = reinterpret_cast<win_window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
			if (!window || !window->_hwnd) continue;
			if (window->_options.offscreen)
			{
				window->show(true);
			}
			else
			{
				// A window restored maximized stays hidden until ShowWindow maximizes it, so it is never
				// seen at its restored size first.
				const auto maximized = window->_options.maximized();
				SetWindowPos(window->_hwnd, nullptr, 0, 0, 0, 0,
				             SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED |
				                 (maximized ? 0 : SWP_SHOWWINDOW));
				ShowWindow(window->_hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
			}
			RedrawWindow(window->_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
		}
	}

	void defer_native_window_moves(const std::span<const platform::window_move> moves)
	{
		struct pending
		{
			win_window* window = nullptr;
			HWND hwnd = nullptr;
			HWND parent = nullptr;
			core::recti bounds;
			core::recti old_bounds;
			bool visible = false;
			bool was_visible = false;
		};

		std::vector<pending> pending_moves;
		pending_moves.reserve(moves.size());
		for (const auto& move : moves)
		{
			auto* window = move.target && move.target->backend() == platform::window_backend::win32
			                   ? static_cast<win_window*>(move.target)
			                   : nullptr;
			if (!window || !window->_hwnd || !IsWindow(window->_hwnd)) continue;
			const auto old_bounds = window->bounds();
			const auto was_visible = window->is_visible();
			if (old_bounds == move.bounds && was_visible == move.visible) continue;
			pending_moves.push_back(
				{window, window->_hwnd, GetParent(window->_hwnd), move.bounds, old_bounds, move.visible, was_visible});
		}
		if (pending_moves.empty()) return;

		for (size_t first = 0; first < pending_moves.size();)
		{
			const auto parent = pending_moves[first].parent;
			size_t last = first + 1;
			while (last < pending_moves.size() && pending_moves[last].parent == parent) ++last;
			const auto count = static_cast<int>(last - first);
			HDWP hdwp = BeginDeferWindowPos(count);
			if (hdwp)
			{
				for (size_t i = first; i < last && hdwp; ++i)
				{
					const auto& move = pending_moves[i];
					UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW;
					if (move.visible != move.was_visible) flags |= move.visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
					hdwp = DeferWindowPos(hdwp, move.hwnd, nullptr, move.bounds.left, move.bounds.top,
					                      move.bounds.width(), move.bounds.height(), flags);
				}
				if (hdwp) EndDeferWindowPos(hdwp);
			}
			if (!hdwp)
			{
				for (size_t i = first; i < last; ++i)
				{
					const auto& move = pending_moves[i];
					UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW;
					if (move.visible != move.was_visible) flags |= move.visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
					SetWindowPos(move.hwnd, nullptr, move.bounds.left, move.bounds.top, move.bounds.width(),
					             move.bounds.height(), flags);
				}
			}

			core::recti vacated;
			for (size_t i = first; i < last; ++i)
			{
				const auto& move = pending_moves[i];
				if (move.visible) RedrawWindow(move.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
				if (move.parent && move.was_visible && !move.old_bounds.is_empty())
					vacated = vacated.make_union(move.old_bounds);
			}
			if (parent && !vacated.is_empty())
			{
				const auto rect = rect_to(vacated);
				RedrawWindow(parent, &rect, nullptr, RDW_INVALIDATE);
			}
			first = last;
		}
	}
}

bool platform::child_windows()
{
	return false;
}

void show_app_windows()
{
	show_native_app_windows();
}

void platform::defer_window_moves(const std::span<const platform::window_move> moves)
{
	defer_native_window_moves(moves);
}

platform::window_ptr platform::create_window(const window_options& options, window_events& events)
{
	if (!platform::is_ui_thread()) return nullptr;
	try
	{
		auto result = std::make_unique<win_window>(options, events);
		if (!create_native(*result)) return nullptr;
		return result;
	}
	catch (...)
	{
		return nullptr;
	}
}

core::recti platform::monitor_work_area(const core::recti bounds)
{
	return monitor_rect(bounds, true);
}

namespace
{
	struct monitor_identity
	{
		std::string id;
		std::string name;
	};

	// The path and the name the display configuration gives each screen showing a view of the desktop, by the GDI name
	// of the view (\\.\DISPLAY1). A view shown on several screens at once, as a duplicated desktop is, takes the first.
	std::map<std::wstring, monitor_identity> monitor_identities()
	{
		std::map<std::wstring, monitor_identity> result;
		std::vector<DISPLAYCONFIG_PATH_INFO> paths;
		std::vector<DISPLAYCONFIG_MODE_INFO> modes;
		LONG status = ERROR_INSUFFICIENT_BUFFER;
		// The configuration can change between asking its size and reading it.
		for (auto attempt = 0; attempt < 3 && status == ERROR_INSUFFICIENT_BUFFER; ++attempt)
		{
			UINT32 path_count = 0;
			UINT32 mode_count = 0;
			status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
			if (status != ERROR_SUCCESS) break;
			paths.resize(path_count);
			modes.resize(mode_count);
			status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(),
			                            nullptr);
			paths.resize(path_count);
		}
		if (status != ERROR_SUCCESS)
		{
			core::log_once("platform", std::format("Cannot read the display configuration: {}", status));
			return result;
		}

		for (const auto& path : paths)
		{
			DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
			source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
			source.header.size = sizeof(source);
			source.header.adapterId = path.sourceInfo.adapterId;
			source.header.id = path.sourceInfo.id;
			DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
			target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
			target.header.size = sizeof(target);
			target.header.adapterId = path.targetInfo.adapterId;
			target.header.id = path.targetInfo.id;
			if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
			    DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS)
				continue;
			result.try_emplace(std::wstring(source.viewGdiDeviceName),
			                   monitor_identity{core::utf16_to_utf8(target.monitorDevicePath),
			                                    core::utf16_to_utf8(target.monitorFriendlyDeviceName)});
		}
		return result;
	}
}

std::vector<platform::monitor> platform::monitors()
{
	struct listing
	{
		std::vector<monitor> monitors;
		// The GDI name of the view each shows, beside it.
		std::vector<std::wstring> views;
	} found;
	const auto add = [](HMONITOR handle, HDC, LPRECT, const LPARAM data) -> BOOL
	{
		MONITORINFOEXW info{};
		info.cbSize = sizeof(info);
		if (GetMonitorInfoW(handle, &info))
		{
			auto& listed = *reinterpret_cast<listing*>(data);
			listed.monitors.push_back({rect_from(info.rcMonitor),
			                           rect_from(info.rcWork),
			                           (info.dwFlags & MONITORINFOF_PRIMARY) != 0,
			                           {},
			                           {}});
			listed.views.emplace_back(info.szDevice);
		}
		return TRUE;
	};
	if (!EnumDisplayMonitors(nullptr, nullptr, add, reinterpret_cast<LPARAM>(&found)))
		core::log("platform", std::format("Cannot list the monitors: {}", GetLastError()));

	const auto identities = monitor_identities();
	for (size_t i = 0; i < found.monitors.size(); ++i)
	{
		auto& m = found.monitors[i];
		if (const auto identity = identities.find(found.views[i]);
		    identity != identities.end() && !identity->second.id.empty())
		{
			m.id = identity->second.id;
			m.name = identity->second.name;
		}
		// Where the configuration cannot say, the view's own name, which holds while the screens stay as they are.
		else m.id = core::utf16_to_utf8(found.views[i]);
	}
	std::ranges::stable_partition(found.monitors, &monitor::primary);
	return std::move(found.monitors);
}

std::string_view platform::placement_setting_name()
{
	return "window_rect";
}

std::optional<platform::window_placement> platform::read_placement(const platform::setting_file_ptr& store,
                                                                   const std::string_view name)
{
	if (!store) return std::nullopt;
	const auto saved_bytes = store->get<std::vector<uint8_t>>({}, name.empty() ? placement_setting_name() : name);
	WINDOWPLACEMENT placement{sizeof(placement)};
	if (!saved_bytes || saved_bytes->size() != sizeof(placement)) return std::nullopt;
	std::memcpy(&placement, saved_bytes->data(), sizeof(placement));
	if (placement.showCmd != SW_SHOW && placement.showCmd != SW_SHOWNORMAL && placement.showCmd != SW_SHOWMAXIMIZED)
		placement.showCmd = SW_SHOWNORMAL;
	if (IsRectEmpty(&placement.rcNormalPosition)) return std::nullopt;

	const auto nearest = MonitorFromRect(&placement.rcNormalPosition, MONITOR_DEFAULTTONEAREST);
	MONITORINFO info{sizeof(info)};
	if (!nearest || !GetMonitorInfoW(nearest, &info)) return std::nullopt;
	const auto monitor = rect_from(info.rcMonitor);
	const auto work = rect_from(info.rcWork);
	const auto saved = platform::placement_to_screen(rect_from(placement.rcNormalPosition), monitor, work);
	const auto saved_rect = rect_to(saved);
	const auto reaches_a_display = MonitorFromRect(&saved_rect, MONITOR_DEFAULTTONULL) != nullptr;
	const auto fitted = platform::window_needs_refit(saved, work, reaches_a_display)
	                        ? platform::fit_window_to_work_area(saved, work)
	                        : saved;
	return platform::window_placement{fitted, placement.showCmd == SW_SHOWMAXIMIZED};
}

void sync_app_window_enabled()
{
	const auto hwnd = app_wnd();
	if (!hwnd) return;
	auto* window = reinterpret_cast<win_window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (window) window->sync_enabled();
}
platform::window* platform_window_from_native(const HWND hwnd)
{
	if (!hwnd) return nullptr;
	auto* window = reinterpret_cast<win_window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	return window;
}

namespace platform
{
	core::recti fit_window_to_work_area(const core::recti saved, const core::recti work_area)
	{
		const auto width = std::min(saved.width(), work_area.width());
		const auto height = std::min(saved.height(), work_area.height());
		const auto x = std::clamp(saved.left, work_area.left, std::max(work_area.left, work_area.right - width));
		const auto y = std::clamp(saved.top, work_area.top, std::max(work_area.top, work_area.bottom - height));
		return {x, y, x + width, y + height};
	}

	core::recti placement_to_screen(const core::recti saved, const core::recti monitor, const core::recti work_area)
	{
		const auto x = work_area.left - monitor.left;
		const auto y = work_area.top - monitor.top;
		return {saved.left + x, saved.top + y, saved.right + x, saved.bottom + y};
	}

	core::recti screen_to_placement(const core::recti screen, const core::recti monitor, const core::recti work_area)
	{
		const auto x = work_area.left - monitor.left;
		const auto y = work_area.top - monitor.top;
		return {screen.left - x, screen.top - y, screen.right - x, screen.bottom - y};
	}

	bool window_needs_refit(const core::recti saved, const core::recti work_area, const bool reaches_a_display)
	{
		if (!reaches_a_display) return true;
		if (saved.width() > work_area.width() || saved.height() > work_area.height()) return true;

		constexpr auto min_visible_cx = 96;
		constexpr auto min_visible_cy = 32;
		const auto overlap_cx = std::min(saved.right, work_area.right) - std::max(saved.left, work_area.left);
		const auto overlap_cy = std::min(saved.bottom, work_area.bottom) - std::max(saved.top, work_area.top);
		return overlap_cx < min_visible_cx || overlap_cy < min_visible_cy;
	}

	bool can_present_maximize_caption_button(const os_release release, const uint32_t root_style)
	{
		const auto has_snap_layouts = release == os_release::windows_11 || release == os_release::windows_later;
		constexpr uint32_t resizable_with_maximize = WS_THICKFRAME | WS_MAXIMIZEBOX;
		return has_snap_layouts && (root_style & resizable_with_maximize) == resizable_with_maximize;
	}

	bool presents_maximize_caption_button(const os_release release, const uint32_t root_style)
	{
		return can_present_maximize_caption_button(release, root_style) && (root_style & WS_MAXIMIZE) == 0;
	}
}

namespace
{
	// A native-only probe keeps the platform test seam independent of the portable control tree.
	class caption_probe_events final : public platform::window_events
	{
		const core::recti _maximize{100, 10, 140, 50};
		bool _pressed = false;
		int _hover = 0;
		int _invocations = 0;

		bool in_maximize(const core::pointi loc) const
		{
			return !_maximize.intersection({loc.x, loc.y, loc.x + 1, loc.y + 1}).is_empty();
		}

	public:
		platform::hit_region hit_test(const core::pointi loc) override
		{
			return in_maximize(loc) ? platform::hit_region::maximize_button : platform::hit_region::client;
		}

		bool on_event(const platform::window_event& event) override
		{
			return platform::dispatch_window_event(event, [this](const platform::window_caption_button_event& e)
			{
				switch (e.action)
				{
				case platform::caption_button_action::hover: _hover = in_maximize(e.loc) ? 1 : 0; break;
				case platform::caption_button_action::leave: _hover = 0; break;
				case platform::caption_button_action::press: _pressed = in_maximize(e.loc); break;
				case platform::caption_button_action::release:
					if (_pressed && in_maximize(e.loc)) ++_invocations;
					_pressed = false;
					break;
				}
			});
		}

		int hover() const { return _hover; }
		int invocations() const { return _invocations; }
	};
}

platform::caption_button_probe platform::probe_toolbar_caption_button()
{
	caption_button_probe result;
	caption_probe_events events;
	window_options options;
	options.spec = app_window_spec{.drawn_caption = true, .resizable = true};
	options.bounds = {0, 0, 400, 200};
	options.visible = false;

	const auto window = create_window(options, events);
	if (!window) return result;

	result.offered = window->presents_caption_button();
	const auto native = window->native_handle().as<HWND>(platform::native_window_kind::win32);
	const auto screen_point = [native](const core::pointi client)
	{
		POINT point{client.x, client.y};
		ClientToScreen(native, &point);
		return MAKELPARAM(point.x, point.y);
	};
	const auto send_hit = [native, &screen_point](const core::pointi client)
	{
		return static_cast<int>(SendMessageW(native, WM_NCHITTEST, 0, screen_point(client)));
	};

	result.maximize_hit = send_hit({120, 30});
	result.other_hit = send_hit({40, 30});

	if (result.offered)
	{
		const auto point = screen_point({120, 30});
		SendMessageW(native, WM_NCMOUSEMOVE, HTMAXBUTTON, point);
		result.hovered_id = events.hover();
		SendMessageW(native, WM_NCLBUTTONDOWN, HTMAXBUTTON, point);
		SendMessageW(native, WM_NCLBUTTONUP, HTMAXBUTTON, point);
		result.maximize_id = 1;
		result.invocations = events.invocations();
		SendMessageW(native, WM_NCMOUSELEAVE, 0, 0);
		result.hover_after_leave = events.hover();
	}

	const auto style = GetWindowLongPtrW(native, GWL_STYLE);
	SetWindowLongPtrW(native, GWL_STYLE, style | WS_MAXIMIZE);
	SetWindowPos(native, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
	result.maximized_hit = send_hit({120, 30});

	SetWindowLongPtrW(native, GWL_STYLE, style & ~(WS_CAPTION | WS_THICKFRAME));
	SetWindowPos(native, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
	result.frameless_hit = send_hit({120, 30});
	return result;
}

core::surface_ptr platform::capture_window_surface(const native_window_handle window_handle)
{
	const auto hwnd = window_handle.as<HWND>(native_window_kind::win32);
	RECT bounds{};
	if (!hwnd || !GetWindowRect(hwnd, &bounds)) return nullptr;

	const auto width = bounds.right - bounds.left;
	const auto height = bounds.bottom - bounds.top;
	if (width < 1 || height < 1) return nullptr;
	const auto failed = [function = __FUNCTION__](const std::string_view step) -> core::surface_ptr
	{
		core::log(function, std::format("Window capture {} failed: {}", step, GetLastError()));
		return {};
	};

	const auto screen_dc = GetDC(nullptr);
	if (!screen_dc) return failed("GetDC");
	const core::scope_exit release_screen([screen_dc] { ReleaseDC(nullptr, screen_dc); });
	const auto memory_dc = CreateCompatibleDC(screen_dc);
	if (!memory_dc) return failed("CreateCompatibleDC");
	const core::scope_exit release_memory([memory_dc] { DeleteDC(memory_dc); });
	const auto bitmap = CreateCompatibleBitmap(screen_dc, width, height);
	if (!bitmap) return failed("CreateCompatibleBitmap");
	const core::scope_exit release_bitmap([bitmap] { DeleteObject(bitmap); });
	const auto previous = SelectObject(memory_dc, bitmap);
	if (!previous || previous == HGDI_ERROR) return failed("SelectObject");
	// The window's own composed content, so another window over it is not captured in its place. The
	// screen is the fallback for a system that cannot render a window's content on request - but not for a cloaked
	// window, an offscreen one, where the screen at its bounds shows other windows instead.
	// PW_RENDERFULLCONTENT, which WinUser.h declares only for Windows 8.1 targets and later.
	constexpr UINT render_full_content = 0x00000002;
	DWORD cloaked = 0;
	const auto is_cloaked = SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
	                        cloaked != 0;
	const auto captured = PrintWindow(hwnd, memory_dc, render_full_content) != FALSE ||
	                      (!is_cloaked && BitBlt(memory_dc, 0, 0, width, height, screen_dc, bounds.left, bounds.top,
	                                             SRCCOPY | CAPTUREBLT) != FALSE);
	const auto capture_error = captured ? ERROR_SUCCESS : GetLastError();
	SelectObject(memory_dc, previous);
	if (!captured)
	{
		core::log(__FUNCTION__, std::format("Window capture BitBlt failed: {}", capture_error));
		return nullptr;
	}

	auto surface = std::make_shared<core::surface>();
	if (!surface->alloc(width, height, core::pixel_format::bgra8, core::orientation::top_left))
	{
		core::log(__FUNCTION__, "Cannot allocate window capture surface");
		return nullptr;
	}
	BITMAPINFO bitmap_info{};
	bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bitmap_info.bmiHeader.biWidth = width;
	bitmap_info.bmiHeader.biHeight = -height;
	bitmap_info.bmiHeader.biPlanes = 1;
	bitmap_info.bmiHeader.biBitCount = 32;
	bitmap_info.bmiHeader.biCompression = BI_RGB;
	const auto row_bytes = static_cast<size_t>(width) * 4;
	std::vector<uint8_t> bitmap_pixels(row_bytes * height);
	const auto copied = GetDIBits(memory_dc, bitmap, 0, height, bitmap_pixels.data(), &bitmap_info, DIB_RGB_COLORS) ==
	                    height;
	if (!copied) return failed("GetDIBits");
	for (auto y = 0; y < height; ++y)
	{
		std::memcpy(surface->pixels_line(y), bitmap_pixels.data() + y * row_bytes, row_bytes);
		auto* pixels = std::bit_cast<core::color32*>(surface->pixels_line(y));
		for (auto x = 0; x < width; ++x) pixels[x] |= 0xff000000u;
	}
	return surface;
}
