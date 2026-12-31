#include "ui/access_element.h"

#include "core/product_names.h"
#include "ui/controls_words.h"

using Microsoft::WRL::ComPtr;

namespace ui {

namespace {
using Way = Accessibility::Way;

// No exception may leave a call from outside. Running out of memory is an answer like any other.
template <class Body>
HRESULT guarded(Body body) noexcept {
    try {
        return body();
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

struct Kind {
    CONTROLTYPEID type;
    const wchar_t* called;   // null: what Windows calls that type
};
Kind kindOf(Role role) {
    switch (role) {
        case Role::None:
        case Role::Group: return {UIA_GroupControlTypeId, nullptr};
        case Role::Button: return {UIA_ButtonControlTypeId, nullptr};
        case Role::CheckBox: return {UIA_CheckBoxControlTypeId, nullptr};
        case Role::Choices: return {UIA_GroupControlTypeId, nullptr};
        case Role::Choice: return {UIA_RadioButtonControlTypeId, nullptr};
        case Role::Tabs: return {UIA_TabControlTypeId, nullptr};
        case Role::Tab: return {UIA_TabItemControlTypeId, nullptr};
        case Role::List: return {UIA_ListControlTypeId, nullptr};
        case Role::ListItem: return {UIA_ListItemControlTypeId, nullptr};
        case Role::Table: return {UIA_DataGridControlTypeId, nullptr};
        case Role::Row: return {UIA_DataItemControlTypeId, nullptr};
        case Role::Cell: return {UIA_TextControlTypeId, nullptr};
        case Role::Header: return {UIA_HeaderControlTypeId, nullptr};
        case Role::HeaderItem: return {UIA_HeaderItemControlTypeId, nullptr};
        case Role::Edit: return {UIA_EditControlTypeId, nullptr};
        case Role::Text: return {UIA_TextControlTypeId, nullptr};
        case Role::Graph: return {UIA_ImageControlTypeId, words::kGraphKind};
        case Role::Dialog: return {UIA_WindowControlTypeId, words::kDialogKind};
        case Role::Menu: return {UIA_MenuControlTypeId, nullptr};
        case Role::MenuItem: return {UIA_MenuItemControlTypeId, nullptr};
        case Role::Splitter: return {UIA_SeparatorControlTypeId, nullptr};
        case Role::ScrollBar: return {UIA_ScrollBarControlTypeId, nullptr};
        case Role::StatusBar: return {UIA_StatusBarControlTypeId, nullptr};
    }
    return {UIA_GroupControlTypeId, nullptr};
}

// What can be done with it, and asked of it beyond its name and place.
bool offers(const PartInfo& it, PATTERNID pattern) {
    switch (pattern) {
        case UIA_InvokePatternId: return it.pressable;
        case UIA_TogglePatternId: return it.checked.has_value();
        case UIA_ValuePatternId: return it.role == Role::Edit;
        case UIA_ExpandCollapsePatternId: return it.expanded.has_value();
        case UIA_SelectionItemPatternId: return it.selected.has_value();
        case UIA_SelectionPatternId:
            return it.role == Role::Table || it.role == Role::Tabs || it.role == Role::Choices || it.role == Role::List;
        case UIA_GridPatternId:
        case UIA_TablePatternId: return it.role == Role::Table;
        case UIA_GridItemPatternId:
        case UIA_TableItemPatternId: return it.role == Role::Cell;
        case UIA_ScrollItemPatternId: return it.revealable;
        case UIA_WindowPatternId: return it.role == Role::Dialog;
        default: return false;
    }
}

// ---------------------------------------------------------------- values as COM wants them
HRESULT putText(const std::wstring& text, VARIANT& out) {
    if (text.empty()) return S_OK;   // (nothing to say: Windows goes on to whatever else may know)
    out.bstrVal = SysAllocStringLen(text.data(), (UINT)text.size());
    if (!out.bstrVal) return E_OUTOFMEMORY;
    out.vt = VT_BSTR;
    return S_OK;
}
HRESULT putNumber(long n, VARIANT& out) {
    out.vt = VT_I4;
    out.lVal = n;
    return S_OK;
}
HRESULT putPosition(int n, VARIANT& out) {
    return n > 0 ? putNumber(n, out) : S_OK;
}   // (0: not said)
HRESULT putFlag(bool on, VARIANT& out) {
    out.vt = VT_BOOL;
    out.boolVal = on ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}

template <class T>
HRESULT put(T* out, T value) {
    if (!out) return E_INVALIDARG;
    *out = value;
    return S_OK;
}
}   // namespace

// ================================================================ life
AccessElement::AccessElement(std::shared_ptr<AccessLink> link, const AccessTarget& target)
    : link_(std::move(link)), target_(target) {
    link_->add(this);
}

AccessElement::~AccessElement() {
    link_->remove(this);
}

ComPtr<AccessElement> AccessElement::make(std::shared_ptr<AccessLink> link, const AccessTarget& target) {
    ComPtr<AccessElement> made;
    made.Attach(new AccessElement(std::move(link), target));   // (it is made with one holder)
    return made;
}

bool AccessElement::holdIfAlive() {
    ULONG n = holders_.load();
    while (n > 0)
        if (holders_.compare_exchange_weak(n, n + 1)) return true;
    return false;
}

ULONG AccessElement::AddRef() {
    return ++holders_;
}

ULONG AccessElement::Release() {
    const ULONG left = --holders_;
    if (left == 0) delete this;
    return left;
}

HRESULT AccessElement::QueryInterface(REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    const auto offer = [&](REFIID wanted, void* as) {
        if (iid == wanted) *out = as;
    };
    offer(__uuidof(IUnknown), simple());
    offer(__uuidof(IRawElementProviderSimple), simple());
    offer(__uuidof(IRawElementProviderFragment), static_cast<IRawElementProviderFragment*>(this));
    if (target_.isWindow()) {   // (what has these is taken for the top of a tree)
        offer(__uuidof(IRawElementProviderFragmentRoot), static_cast<IRawElementProviderFragmentRoot*>(this));
        offer(__uuidof(IRawElementProviderHwndOverride), static_cast<IRawElementProviderHwndOverride*>(this));
    } else {
        offer(__uuidof(IInvokeProvider), static_cast<IInvokeProvider*>(this));
        offer(__uuidof(IToggleProvider), static_cast<IToggleProvider*>(this));
        offer(__uuidof(IValueProvider), static_cast<IValueProvider*>(this));
        offer(__uuidof(IExpandCollapseProvider), static_cast<IExpandCollapseProvider*>(this));
        offer(__uuidof(ISelectionProvider), static_cast<ISelectionProvider*>(this));
        offer(__uuidof(ISelectionItemProvider), static_cast<ISelectionItemProvider*>(this));
        offer(__uuidof(IGridProvider), static_cast<IGridProvider*>(this));
        offer(__uuidof(IGridItemProvider), static_cast<IGridItemProvider*>(this));
        offer(__uuidof(ITableProvider), static_cast<ITableProvider*>(this));
        offer(__uuidof(ITableItemProvider), static_cast<ITableItemProvider*>(this));
        offer(__uuidof(IScrollItemProvider), static_cast<IScrollItemProvider*>(this));
        offer(__uuidof(IWindowProvider), static_cast<IWindowProvider*>(this));
    }
    if (!*out) return E_NOINTERFACE;
    AddRef();
    return S_OK;
}

// ================================================================ asking
HRESULT AccessElement::state(AccessState& out) const {
    return link_->ask<AccessState>([t = target_](Accessibility& a, AccessState& s) { return a.state(t, s); }, out);
}

// The window, or the control of Windows, that this stands for as well; null: none. (No part of a widget
// is one. That is answered here, because it is asked of every row and cell there is.)
HWND AccessElement::native() const {
    AccessState s;
    return target_.part.whole() && SUCCEEDED(state(s)) ? s.native : nullptr;
}

HRESULT AccessElement::act(PartAction what) const {
    return guarded([&] {
        char nothing = 0;
        return link_->ask<char>([t = target_, what](Accessibility& a, char&) { return a.act(t, what); }, nothing);
    });
}

template <class Interface>
HRESULT AccessElement::give(const std::optional<AccessTarget>& found, Interface** out) const {
    if (!found) return S_OK;
    *out = make(link_, *found).Detach();
    return S_OK;
}

HRESULT AccessElement::give(const std::vector<AccessTarget>& found, SAFEARRAY** out) const {
    SAFEARRAY* const all = SafeArrayCreateVector(VT_UNKNOWN, 0, (ULONG)found.size());
    if (!all) return E_OUTOFMEMORY;
    bool whole = false;
    const tw::ScopeExit giveUp{[&] {
        if (!whole) SafeArrayDestroy(all);
    }};
    for (LONG i = 0; i < (LONG)found.size(); ++i) {
        const ComPtr<AccessElement> e = make(link_, found[(size_t)i]);
        const HRESULT hr = SafeArrayPutElement(all, &i, static_cast<IUnknown*>(e->simple()));
        if (FAILED(hr)) return hr;
    }
    whole = true;
    *out = all;
    return S_OK;
}

// ================================================================ what it is
HRESULT AccessElement::get_ProviderOptions(ProviderOptions* out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        // Not UseComThreading: the window's thread has set up no COM, and need not. We bring every call
        // to it ourselves.
        *out = ProviderOptions_ServerSideProvider;
        // A text box: Windows knows its control already, and hears more about it from here.
        if (!target_.isWindow() && native())
            *out = ProviderOptions_ServerSideProvider | ProviderOptions_OverrideProvider;
        return S_OK;
    });
}

HRESULT AccessElement::GetPatternProvider(PATTERNID pattern, IUnknown** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (target_.isWindow()) return S_OK;   // (moving, sizing, closing: Windows knows how, for every window)
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        if (!offers(s.info, pattern)) return S_OK;
        *out = simple();
        AddRef();
        return S_OK;
    });
}

HRESULT AccessElement::GetPropertyValue(PROPERTYID property, VARIANT* out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        VariantInit(out);
        if (target_.isWindow()) return S_OK;   // (its title and the rest are known to Windows)
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        const PartInfo& it = s.info;
        switch (property) {
            case UIA_ControlTypePropertyId: return putNumber(kindOf(it.role).type, *out);
            case UIA_LocalizedControlTypePropertyId: {
                const wchar_t* const called = kindOf(it.role).called;
                return called ? putText(called, *out) : S_OK;
            }
            case UIA_NamePropertyId: return putText(it.name, *out);
            case UIA_AutomationIdPropertyId: return putText(it.id, *out);
            case UIA_HelpTextPropertyId: return putText(it.help, *out);
            case UIA_AcceleratorKeyPropertyId: return putText(it.keys, *out);
            case UIA_ItemStatusPropertyId: return putText(it.status, *out);
            case UIA_FrameworkIdPropertyId: return putText(L"" TW_PRODUCT_ID, *out);
            case UIA_IsEnabledPropertyId: return putFlag(it.enabled, *out);
            case UIA_IsKeyboardFocusablePropertyId: return putFlag(it.focusable && it.enabled, *out);
            case UIA_HasKeyboardFocusPropertyId: return putFlag(s.hasKeyboard, *out);
            case UIA_IsOffscreenPropertyId: return putFlag(!it.onScreen, *out);
            case UIA_IsControlElementPropertyId: return putFlag(true, *out);
            // (What there is to read, without what is only there to work the window with.)
            case UIA_IsContentElementPropertyId:
                return putFlag(it.role != Role::Splitter && it.role != Role::ScrollBar && it.role != Role::Header &&
                                   it.role != Role::HeaderItem,
                               *out);
            case UIA_LevelPropertyId: return putPosition(it.level, *out);
            case UIA_PositionInSetPropertyId: return putPosition(it.position, *out);
            case UIA_SizeOfSetPropertyId: return putPosition(it.count, *out);
            case UIA_IsDialogPropertyId: return it.role == Role::Dialog ? putFlag(true, *out) : S_OK;
            default: return S_OK;   // (VT_EMPTY: we have nothing to say about that)
        }
    });
}

HRESULT AccessElement::get_HostRawElementProvider(IRawElementProviderSimple** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        const HWND control = native();
        return control ? UiaHostProviderFromHwnd(control, out) : S_OK;
    });
}

// ================================================================ where it is
HRESULT AccessElement::Navigate(NavigateDirection direction, IRawElementProviderFragment** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Way way = Way::Parent;
        switch (direction) {
            case NavigateDirection_Parent: way = Way::Parent; break;
            case NavigateDirection_NextSibling: way = Way::Next; break;
            case NavigateDirection_PreviousSibling: way = Way::Previous; break;
            case NavigateDirection_FirstChild: way = Way::First; break;
            case NavigateDirection_LastChild: way = Way::Last; break;
            default: return E_INVALIDARG;
        }
        Accessibility::Found found;
        const HRESULT hr = link_->ask<Accessibility::Found>(
            [t = target_, way](Accessibility& a, Accessibility::Found& f) {
                f = a.go(t, way);
                return S_OK;
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

HRESULT AccessElement::GetRuntimeId(SAFEARRAY** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        // (what is a window has the number of the window, which Windows knows)
        if (target_.isWindow() || native()) return S_OK;
        const Part& p = target_.part;
        const int id[] = {UiaAppendRuntimeId, (int)target_.widget,     p.kind,
                          (int)(u32)p.key,    (int)(u32)(p.key >> 32), p.sub};
        SAFEARRAY* const all = SafeArrayCreateVector(VT_I4, 0, _countof(id));
        if (!all) return E_OUTOFMEMORY;
        for (LONG i = 0; i < (LONG)_countof(id); ++i) {
            int one = id[i];
            if (const HRESULT hr = SafeArrayPutElement(all, &i, &one); FAILED(hr)) {
                SafeArrayDestroy(all);
                return hr;
            }
        }
        *out = all;
        return S_OK;
    });
}

HRESULT AccessElement::get_BoundingRectangle(UiaRect* out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = UiaRect{};
        if (target_.isWindow()) return S_OK;   // (empty: Windows knows where its windows are)
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        *out = UiaRect{s.left, s.top, s.width, s.height};
        return S_OK;
    });
}

HRESULT AccessElement::GetEmbeddedFragmentRoots(SAFEARRAY** out) {
    return put<SAFEARRAY*>(out, nullptr);
}

HRESULT AccessElement::SetFocus() {
    return target_.isWindow() ? S_OK : act(PartAction::Focus);
}

HRESULT AccessElement::get_FragmentRoot(IRawElementProviderFragmentRoot** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        return give(AccessTarget{}, out);
    });
}

// ================================================================ the window
HRESULT AccessElement::ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Accessibility::Found found;
        const HRESULT hr = link_->ask<Accessibility::Found>(
            [x, y](Accessibility& a, Accessibility::Found& f) {
                f = a.under(x, y);
                return S_OK;
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

HRESULT AccessElement::GetFocus(IRawElementProviderFragment** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Accessibility::Found found;
        const HRESULT hr = link_->ask<Accessibility::Found>(
            [](Accessibility& a, Accessibility::Found& f) {
                f = a.keyboardAt();
                return S_OK;
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

HRESULT AccessElement::GetOverrideProviderForHwnd(HWND window, IRawElementProviderSimple** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Accessibility::Found found;
        const HRESULT hr = link_->ask<Accessibility::Found>(
            [window](Accessibility& a, Accessibility::Found& f) {
                f = a.standsFor(window);
                return S_OK;
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

// ================================================================ pressing, ticking, opening, text
HRESULT AccessElement::Invoke() {
    return act(PartAction::Press);
}
HRESULT AccessElement::Toggle() {
    return act(PartAction::Press);
}
HRESULT AccessElement::Expand() {
    return act(PartAction::Expand);
}
HRESULT AccessElement::Collapse() {
    return act(PartAction::Collapse);
}

HRESULT AccessElement::get_ToggleState(ToggleState* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        return put(out, s.info.checked.value_or(false) ? ToggleState_On : ToggleState_Off);
    });
}

HRESULT AccessElement::get_ExpandCollapseState(ExpandCollapseState* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        const std::optional<bool>& open = s.info.expanded;
        return put(out, !open   ? ExpandCollapseState_LeafNode
                        : *open ? ExpandCollapseState_Expanded
                                : ExpandCollapseState_Collapsed);
    });
}

HRESULT AccessElement::SetValue(LPCWSTR text) {
    return guarded([&]() -> HRESULT {
        if (!text) return E_INVALIDARG;
        char nothing = 0;
        return link_->ask<char>(
            [t = target_, now = std::wstring(text)](Accessibility& a, char&) { return a.setValue(t, now); }, nothing);
    });
}

HRESULT AccessElement::get_Value(BSTR* out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        *out = SysAllocStringLen(s.info.value.data(), (UINT)s.info.value.size());
        return *out ? S_OK : E_OUTOFMEMORY;
    });
}

HRESULT AccessElement::get_IsReadOnly(BOOL* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        return put<BOOL>(out, !s.info.enabled);
    });
}

// ================================================================ selection
HRESULT AccessElement::GetSelection(SAFEARRAY** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        std::vector<AccessTarget> found;
        const HRESULT hr = link_->ask<std::vector<AccessTarget>>(
            [t = target_](Accessibility& a, std::vector<AccessTarget>& f) {
                f = a.selected(t);
                return S_OK;
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

HRESULT AccessElement::get_CanSelectMultiple(BOOL* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        return put<BOOL>(out, s.info.severalSelected);
    });
}

HRESULT AccessElement::get_IsSelectionRequired(BOOL* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        // (one of them is always open)
        return put<BOOL>(out, s.info.role == Role::Tabs || s.info.role == Role::Choices);
    });
}

HRESULT AccessElement::Select() {
    return act(PartAction::Select);
}
HRESULT AccessElement::AddToSelection() {
    return act(PartAction::AddToSelection);
}
HRESULT AccessElement::RemoveFromSelection() {
    return act(PartAction::RemoveFromSelection);
}

HRESULT AccessElement::get_IsSelected(BOOL* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        return put<BOOL>(out, s.info.selected.value_or(false));
    });
}

HRESULT AccessElement::get_SelectionContainer(IRawElementProviderSimple** out) {
    return get_ContainingGrid(out);
}

// ================================================================ rows and columns
HRESULT AccessElement::GetItem(int row, int column, IRawElementProviderSimple** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Accessibility::Found found;
        const HRESULT hr = link_->ask<Accessibility::Found>(
            [t = target_, row, column](Accessibility& a, Accessibility::Found& f) {
                f = a.cellAt(t, row, column);
                return f ? S_OK : E_INVALIDARG;   // (no such row or column)
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

// One number out of what is known about it.
#define TW_ACCESS_NUMBER(method, value)                                                                                \
    HRESULT AccessElement::method(int* out) {                                                                          \
        return guarded([&]() -> HRESULT {                                                                              \
            AccessState s;                                                                                             \
            if (const HRESULT hr = state(s); FAILED(hr)) return hr;                                                    \
            return put(out, std::max(0, s.info.value));                                                                \
        });                                                                                                            \
    }
TW_ACCESS_NUMBER(get_RowCount, rows)
TW_ACCESS_NUMBER(get_ColumnCount, columns)
TW_ACCESS_NUMBER(get_Row, row)
TW_ACCESS_NUMBER(get_Column, column)
#undef TW_ACCESS_NUMBER

HRESULT AccessElement::get_RowSpan(int* out) {
    return put(out, 1);
}
HRESULT AccessElement::get_ColumnSpan(int* out) {
    return put(out, 1);
}

HRESULT AccessElement::get_ContainingGrid(IRawElementProviderSimple** out) {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        return give(AccessTarget{target_.widget, Part{}}, out);
    });
}

HRESULT AccessElement::headings(SAFEARRAY** out) const {
    return guarded([&]() -> HRESULT {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        std::vector<AccessTarget> found;
        const HRESULT hr = link_->ask<std::vector<AccessTarget>>(
            [t = target_](Accessibility& a, std::vector<AccessTarget>& f) {
                f = a.headingsOf(t);
                return S_OK;
            },
            found);
        return FAILED(hr) ? hr : give(found, out);
    });
}

HRESULT AccessElement::GetColumnHeaders(SAFEARRAY** out) {
    return headings(out);
}
HRESULT AccessElement::GetColumnHeaderItems(SAFEARRAY** out) {
    return headings(out);
}
HRESULT AccessElement::GetRowHeaders(SAFEARRAY** out) {
    return put<SAFEARRAY*>(out, nullptr);
}
HRESULT AccessElement::GetRowHeaderItems(SAFEARRAY** out) {
    return put<SAFEARRAY*>(out, nullptr);
}
HRESULT AccessElement::get_RowOrColumnMajor(RowOrColumnMajor* out) {
    return put(out, RowOrColumnMajor_RowMajor);
}

// ================================================================ scrolling, and dialogs as windows
HRESULT AccessElement::ScrollIntoView() {
    return act(PartAction::Reveal);
}

HRESULT AccessElement::SetVisualState(WindowVisualState) {
    return (HRESULT)UIA_E_NOTSUPPORTED;
}
HRESULT AccessElement::Close() {
    return act(PartAction::Close);
}
HRESULT AccessElement::WaitForInputIdle(int, BOOL* out) {
    return put<BOOL>(out, TRUE);
}
HRESULT AccessElement::get_CanMaximize(BOOL* out) {
    return put<BOOL>(out, FALSE);
}
HRESULT AccessElement::get_CanMinimize(BOOL* out) {
    return put<BOOL>(out, FALSE);
}
HRESULT AccessElement::get_IsModal(BOOL* out) {
    return put<BOOL>(out, TRUE);
}
HRESULT AccessElement::get_WindowVisualState(WindowVisualState* out) {
    return put(out, WindowVisualState_Normal);
}
HRESULT AccessElement::get_IsTopmost(BOOL* out) {
    return put<BOOL>(out, FALSE);
}

HRESULT AccessElement::get_WindowInteractionState(WindowInteractionState* out) {
    return guarded([&]() -> HRESULT {
        AccessState s;
        if (const HRESULT hr = state(s); FAILED(hr)) return hr;
        return put(out, s.info.enabled ? WindowInteractionState_ReadyForUserInteraction
                                       : WindowInteractionState_BlockedByModalWindow);
    });
}

}   // namespace ui
