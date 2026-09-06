// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows UI Automation provider exposing libdesktop's portable accessibility_provider tree
// (buttons, checkboxes, radios, edits, sliders, dropdowns, links, text, progress bars) to screen readers
// and UIA clients via WM_GETOBJECT.

#include "uia_internal.h"

#include <objbase.h>
#include <oleauto.h>
#include <UIAutomation.h>

#include <atomic>
#include <memory>

namespace
{
	using UiaReturnRawElementProviderFn = LRESULT(WINAPI*)(HWND, WPARAM, LPARAM, IRawElementProviderSimple*);
	using UiaHostProviderFromHwndFn = HRESULT(WINAPI*)(HWND, IRawElementProviderSimple**);
	using UiaDisconnectProviderFn = HRESULT(WINAPI*)(IRawElementProviderSimple*);

	struct uia_api
	{
		UiaReturnRawElementProviderFn return_provider = nullptr;
		UiaHostProviderFromHwndFn host_from_hwnd = nullptr;
		UiaDisconnectProviderFn disconnect = nullptr;

		uia_api()
		{
			if (const HMODULE mod = LoadLibraryW(L"uiautomationcore.dll"))
			{
				return_provider = reinterpret_cast<UiaReturnRawElementProviderFn>(
					GetProcAddress(mod, "UiaReturnRawElementProvider"));
				host_from_hwnd = reinterpret_cast<UiaHostProviderFromHwndFn>(
					GetProcAddress(mod, "UiaHostProviderFromHwnd"));
				disconnect = reinterpret_cast<UiaDisconnectProviderFn>(GetProcAddress(mod, "UiaDisconnectProvider"));
			}
		}

		bool ready() const noexcept { return return_provider != nullptr && host_from_hwnd != nullptr; }
	};

	const uia_api& uia()
	{
		static const uia_api instance;
		return instance;
	}

	CONTROLTYPEID control_type_for(const platform::a11y_role role) noexcept
	{
		switch (role)
		{
		case platform::a11y_role::window: return UIA_WindowControlTypeId;
		case platform::a11y_role::pane: return UIA_PaneControlTypeId;
		case platform::a11y_role::button: return UIA_ButtonControlTypeId;
		case platform::a11y_role::checkbox: return UIA_CheckBoxControlTypeId;
		case platform::a11y_role::radio_button: return UIA_RadioButtonControlTypeId;
		case platform::a11y_role::edit: return UIA_EditControlTypeId;
		case platform::a11y_role::slider: return UIA_SliderControlTypeId;
		case platform::a11y_role::combo_box: return UIA_ComboBoxControlTypeId;
		case platform::a11y_role::tab_item: return UIA_TabItemControlTypeId;
		case platform::a11y_role::text: return UIA_TextControlTypeId;
		case platform::a11y_role::link: return UIA_HyperlinkControlTypeId;
		case platform::a11y_role::progress_bar: return UIA_ProgressBarControlTypeId;
		case platform::a11y_role::list: return UIA_ListControlTypeId;
		case platform::a11y_role::list_item: return UIA_ListItemControlTypeId;
		case platform::a11y_role::toolbar: return UIA_ToolBarControlTypeId;
		case platform::a11y_role::menu_bar: return UIA_MenuBarControlTypeId;
		case platform::a11y_role::menu_item: return UIA_MenuItemControlTypeId;
		}
		return UIA_PaneControlTypeId;
	}

	SAFEARRAY* make_runtime_id(const int32_t node_id)
	{
		int ids[2] = {UiaAppendRuntimeId, static_cast<int>(node_id)};
		SAFEARRAY* arr = SafeArrayCreateVector(VT_I4, 0, 2);
		if (!arr) return nullptr;
		for (LONG i = 0; i < 2; ++i) SafeArrayPutElement(arr, &i, &ids[i]);
		return arr;
	}

	UiaRect to_uia_rect(const core::recti r) noexcept
	{
		return {static_cast<double>(r.left), static_cast<double>(r.top), static_cast<double>(std::max(0, r.width())),
		        static_cast<double>(std::max(0, r.height()))};
	}

	struct shared_state
	{
		HWND hwnd = nullptr;
		platform::accessibility_provider* provider = nullptr;
	};

	class window_uia_provider;

	class node_uia_provider final :
		public IRawElementProviderSimple,
		public IRawElementProviderFragment,
		public IInvokeProvider,
		public IToggleProvider,
		public IValueProvider,
		public IRangeValueProvider
	{
		std::atomic_long _ref{1};
		std::shared_ptr<shared_state> _state;
		window_uia_provider* _root = nullptr; // AddRef'd
		int32_t _id = 0;

		bool find_node(platform::a11y_node& out) const
		{
			if (!_state || !_state->provider) return false;
			for (const auto& n : _state->provider->accessibility_nodes())
			{
				if (n.id == _id)
				{
					out = n;
					return true;
				}
			}
			return false;
		}

	public:
		node_uia_provider(std::shared_ptr<shared_state> state, window_uia_provider* root, int32_t id);
		~node_uia_provider();

		ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++_ref); }

		ULONG STDMETHODCALLTYPE Release() override
		{
			const auto count = --_ref;
			if (count == 0) delete this;
			return static_cast<ULONG>(count);
		}

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
		{
			if (!ppv) return E_POINTER;
			*ppv = nullptr;
			if (riid == IID_IUnknown || riid == IID_IRawElementProviderSimple)
				*ppv = static_cast<IRawElementProviderSimple*>(this);
			else if (riid == IID_IRawElementProviderFragment) *ppv = static_cast<IRawElementProviderFragment*>(this);
			else if (riid == IID_IInvokeProvider) *ppv = static_cast<IInvokeProvider*>(this);
			else if (riid == IID_IToggleProvider) *ppv = static_cast<IToggleProvider*>(this);
			else if (riid == IID_IValueProvider) *ppv = static_cast<IValueProvider*>(this);
			else if (riid == IID_IRangeValueProvider) *ppv = static_cast<IRangeValueProvider*>(this);
			else return E_NOINTERFACE;
			AddRef();
			return S_OK;
		}

		// IRawElementProviderSimple
		HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* out) override
		{
			if (!out) return E_POINTER;
			*out = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pattern, IUnknown** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			platform::a11y_node n;
			if (!find_node(n)) return S_OK;

			if (pattern == UIA_TogglePatternId && n.checkable)
			{
				*out = static_cast<IToggleProvider*>(this);
				AddRef();
			}
			else if (pattern == UIA_InvokePatternId &&
			         (n.role == platform::a11y_role::button || n.role == platform::a11y_role::link ||
			          n.role == platform::a11y_role::tab_item || n.role == platform::a11y_role::combo_box ||
			          n.role == platform::a11y_role::menu_item))
			{
				*out = static_cast<IInvokeProvider*>(this);
				AddRef();
			}
			else if (pattern == UIA_ValuePatternId && n.has_value)
			{
				*out = static_cast<IValueProvider*>(this);
				AddRef();
			}
			else if (pattern == UIA_RangeValuePatternId && n.has_range)
			{
				*out = static_cast<IRangeValueProvider*>(this);
				AddRef();
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID prop, VARIANT* out) override
		{
			if (!out) return E_POINTER;
			VariantInit(out);
			platform::a11y_node n;
			if (!find_node(n)) return S_OK;

			switch (prop)
			{
			case UIA_ControlTypePropertyId:
				out->vt = VT_I4;
				out->lVal = control_type_for(n.role);
				break;
			case UIA_NamePropertyId:
			{
				const auto w = core::utf8_to_utf16(n.name);
				out->vt = VT_BSTR;
				out->bstrVal = SysAllocStringLen(w.data(), static_cast<UINT>(w.size()));
				break;
			}
			case UIA_IsEnabledPropertyId:
				out->vt = VT_BOOL;
				out->boolVal = n.enabled ? VARIANT_TRUE : VARIANT_FALSE;
				break;
			case UIA_IsKeyboardFocusablePropertyId:
				out->vt = VT_BOOL;
				out->boolVal = n.focusable ? VARIANT_TRUE : VARIANT_FALSE;
				break;
			case UIA_HasKeyboardFocusPropertyId:
				out->vt = VT_BOOL;
				out->boolVal = n.focused ? VARIANT_TRUE : VARIANT_FALSE;
				break;
			case UIA_IsContentElementPropertyId:
			case UIA_IsControlElementPropertyId:
				out->vt = VT_BOOL;
				out->boolVal = VARIANT_TRUE;
				break;
			default: break;
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			return S_OK;
		}

		// IRawElementProviderFragment
		HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override;

		HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override
		{
			if (!out) return E_POINTER;
			*out = make_runtime_id(_id);
			return *out ? S_OK : E_OUTOFMEMORY;
		}

		HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			*out = find_node(n) ? to_uia_rect(n.screen_bounds) : UiaRect{0, 0, 0, 0};
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetFocus() override
		{
			if (!_state || !_state->provider) return UIA_E_ELEMENTNOTAVAILABLE;
			return _state->provider->accessibility_set_focus(_id) ? S_OK : E_FAIL;
		}

		HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** out) override;

		// IInvokeProvider
		HRESULT STDMETHODCALLTYPE Invoke() override
		{
			if (!_state || !_state->provider) return UIA_E_ELEMENTNOTAVAILABLE;
			return _state->provider->accessibility_invoke(_id) ? S_OK : E_FAIL;
		}

		// IToggleProvider
		HRESULT STDMETHODCALLTYPE Toggle() override { return Invoke(); }

		HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			if (!find_node(n)) return UIA_E_ELEMENTNOTAVAILABLE;
			*out = n.checked ? ToggleState_On : ToggleState_Off;
			return S_OK;
		}

		// IValueProvider
		HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR val) override
		{
			if (!_state || !_state->provider) return UIA_E_ELEMENTNOTAVAILABLE;
			const auto utf8 = val ? core::utf16_to_utf8(val) : std::string{};
			return _state->provider->accessibility_set_value(_id, utf8) ? S_OK : E_FAIL;
		}

		HRESULT STDMETHODCALLTYPE get_Value(BSTR* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			if (!find_node(n)) return UIA_E_ELEMENTNOTAVAILABLE;
			const auto w = core::utf8_to_utf16(n.value);
			*out = SysAllocStringLen(w.data(), static_cast<UINT>(w.size()));
			return *out ? S_OK : E_OUTOFMEMORY;
		}

		HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			if (!find_node(n)) return UIA_E_ELEMENTNOTAVAILABLE;
			*out = n.read_only ? TRUE : FALSE;
			return S_OK;
		}

		// IRangeValueProvider
		HRESULT STDMETHODCALLTYPE SetValue(const double val) override
		{
			if (!_state || !_state->provider) return UIA_E_ELEMENTNOTAVAILABLE;
			return _state->provider->accessibility_set_range_value(_id, val) ? S_OK : E_FAIL;
		}

		HRESULT STDMETHODCALLTYPE get_Value(double* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			if (!find_node(n)) return UIA_E_ELEMENTNOTAVAILABLE;
			*out = n.range_value;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_Maximum(double* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			if (!find_node(n)) return UIA_E_ELEMENTNOTAVAILABLE;
			*out = n.range_max;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_Minimum(double* out) override
		{
			if (!out) return E_POINTER;
			platform::a11y_node n;
			if (!find_node(n)) return UIA_E_ELEMENTNOTAVAILABLE;
			*out = n.range_min;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_LargeChange(double* out) override
		{
			if (!out) return E_POINTER;
			*out = 10.0;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_SmallChange(double* out) override
		{
			if (!out) return E_POINTER;
			*out = 1.0;
			return S_OK;
		}
	};

	class window_uia_provider final :
		public IRawElementProviderSimple,
		public IRawElementProviderFragment,
		public IRawElementProviderFragmentRoot
	{
		std::atomic_long _ref{1};
		std::shared_ptr<shared_state> _state;

	public:
		explicit window_uia_provider(std::shared_ptr<shared_state> state) : _state(std::move(state)) {}

		node_uia_provider* make_node(const int32_t id) { return new node_uia_provider(_state, this, id); }

		ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++_ref); }

		ULONG STDMETHODCALLTYPE Release() override
		{
			const auto count = --_ref;
			if (count == 0) delete this;
			return static_cast<ULONG>(count);
		}

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
		{
			if (!ppv) return E_POINTER;
			*ppv = nullptr;
			if (riid == IID_IUnknown || riid == IID_IRawElementProviderSimple)
				*ppv = static_cast<IRawElementProviderSimple*>(this);
			else if (riid == IID_IRawElementProviderFragment) *ppv = static_cast<IRawElementProviderFragment*>(this);
			else if (riid == IID_IRawElementProviderFragmentRoot)
				*ppv = static_cast<IRawElementProviderFragmentRoot*>(this);
			else return E_NOINTERFACE;
			AddRef();
			return S_OK;
		}

		// IRawElementProviderSimple
		HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* out) override
		{
			if (!out) return E_POINTER;
			*out = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID prop, VARIANT* out) override
		{
			if (!out) return E_POINTER;
			VariantInit(out);
			if (prop == UIA_ControlTypePropertyId)
			{
				out->vt = VT_I4;
				out->lVal = UIA_WindowControlTypeId;
			}
			else if (prop == UIA_IsContentElementPropertyId || prop == UIA_IsControlElementPropertyId)
			{
				out->vt = VT_BOOL;
				out->boolVal = VARIANT_TRUE;
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			if (!_state || !_state->hwnd || !uia().host_from_hwnd) return S_OK;
			return uia().host_from_hwnd(_state->hwnd, out);
		}

		// IRawElementProviderFragment
		HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			if (!_state || !_state->provider) return S_OK;
			if (direction == NavigateDirection_FirstChild || direction == NavigateDirection_LastChild)
			{
				const auto nodes = _state->provider->accessibility_nodes();
				if (nodes.empty()) return S_OK;
				const auto id = direction == NavigateDirection_FirstChild ? nodes.front().id : nodes.back().id;
				*out = static_cast<IRawElementProviderFragment*>(make_node(id));
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr; // Host HWND provides root runtime id.
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* out) override
		{
			if (!out) return E_POINTER;
			RECT rc{};
			if (_state && _state->hwnd && GetWindowRect(_state->hwnd, &rc))
				*out = {static_cast<double>(rc.left), static_cast<double>(rc.top),
				        static_cast<double>(rc.right - rc.left), static_cast<double>(rc.bottom - rc.top)};
			else *out = {0, 0, 0, 0};
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetFocus() override
		{
			if (_state && _state->hwnd) ::SetFocus(_state->hwnd);
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** out) override
		{
			if (!out) return E_POINTER;
			*out = static_cast<IRawElementProviderFragmentRoot*>(this);
			AddRef();
			return S_OK;
		}

		// IRawElementProviderFragmentRoot
		HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(const double x, const double y,
		                                                   IRawElementProviderFragment** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			if (!_state || !_state->provider) return S_OK;
			const auto id = _state->provider->accessibility_hit_test({core::round(x), core::round(y)});
			if (id != 0) *out = static_cast<IRawElementProviderFragment*>(make_node(id));
			else
			{
				*out = static_cast<IRawElementProviderFragment*>(this);
				AddRef();
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** out) override
		{
			if (!out) return E_POINTER;
			*out = nullptr;
			if (!_state || !_state->provider) return S_OK;
			const auto id = _state->provider->accessibility_focused_id();
			if (id != 0) *out = static_cast<IRawElementProviderFragment*>(make_node(id));
			else
			{
				*out = static_cast<IRawElementProviderFragment*>(this);
				AddRef();
			}
			return S_OK;
		}
	};

	node_uia_provider::node_uia_provider(std::shared_ptr<shared_state> state, window_uia_provider* root,
	                                     const int32_t id) : _state(std::move(state)), _root(root), _id(id)
	{
		if (_root) _root->AddRef();
	}

	node_uia_provider::~node_uia_provider()
	{
		if (_root) _root->Release();
	}

	HRESULT STDMETHODCALLTYPE node_uia_provider::Navigate(NavigateDirection direction,
	                                                      IRawElementProviderFragment** out)
	{
		if (!out) return E_POINTER;
		*out = nullptr;
		if (!_state || !_state->provider) return S_OK;

		if (direction == NavigateDirection_Parent)
		{
			if (_root)
			{
				*out = static_cast<IRawElementProviderFragment*>(_root);
				_root->AddRef();
			}
			return S_OK;
		}

		if (direction == NavigateDirection_NextSibling || direction == NavigateDirection_PreviousSibling)
		{
			const auto nodes = _state->provider->accessibility_nodes();
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				if (nodes[i].id != _id) continue;
				if (direction == NavigateDirection_NextSibling && i + 1 < nodes.size())
					*out = static_cast<IRawElementProviderFragment*>(_root->make_node(nodes[i + 1].id));
				else if (direction == NavigateDirection_PreviousSibling && i > 0)
					*out = static_cast<IRawElementProviderFragment*>(_root->make_node(nodes[i - 1].id));
				break;
			}
		}
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE node_uia_provider::get_FragmentRoot(IRawElementProviderFragmentRoot** out)
	{
		if (!out) return E_POINTER;
		*out = _root ? static_cast<IRawElementProviderFragmentRoot*>(_root) : nullptr;
		if (*out) (*out)->AddRef();
		return S_OK;
	}
}

struct platform::win_detail::uia_window_bridge
{
	std::shared_ptr<shared_state> state;
	window_uia_provider* root = nullptr;
};

LRESULT platform::win_detail::handle_uia_get_object(const HWND hwnd, const WPARAM wparam, const LPARAM lparam,
                                                    accessibility_provider* const provider, uia_window_bridge*& bridge)
{
	if (!provider || static_cast<long>(lparam) != UiaRootObjectId || !uia().ready()) return 0;

	if (!bridge)
	{
		bridge = new uia_window_bridge;
		bridge->state = std::make_shared<shared_state>();
		bridge->state->hwnd = hwnd;
		bridge->state->provider = provider;
		bridge->root = new window_uia_provider(bridge->state);
	}
	else
	{
		bridge->state->hwnd = hwnd;
		bridge->state->provider = provider;
	}

	return uia().return_provider(hwnd, wparam, lparam, static_cast<IRawElementProviderSimple*>(bridge->root));
}

void platform::win_detail::detach_uia_bridge(uia_window_bridge*& bridge)
{
	if (!bridge) return;
	if (bridge->state)
	{
		bridge->state->provider = nullptr;
		bridge->state->hwnd = nullptr;
	}
	if (bridge->root)
	{
		if (uia().disconnect) uia().disconnect(static_cast<IRawElementProviderSimple*>(bridge->root));
		bridge->root->Release();
		bridge->root = nullptr;
	}
	delete bridge;
	bridge = nullptr;
}
