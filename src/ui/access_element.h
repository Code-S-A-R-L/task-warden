// One thing in a window as UI Automation sees it: the window itself, a widget, or a part of one. Made
// when somebody asks, gone when nobody holds it any more. It knows nothing itself: it passes on every
// question (see ui/access_link.h, which also says on which thread it is asked).
#pragma once

#include "core/common.h"

#include <objbase.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include "ui/access.h"

namespace ui {

// It has the methods of every control pattern there is a use for here, and says in GetPatternProvider
// which of them mean anything for what it stands for at the moment.
class AccessElement final : public IRawElementProviderSimple,
                            public IRawElementProviderFragment,
                            public IRawElementProviderFragmentRoot,
                            public IRawElementProviderHwndOverride,
                            public IInvokeProvider,
                            public IToggleProvider,
                            public IValueProvider,
                            public IExpandCollapseProvider,
                            public ISelectionProvider,
                            public ISelectionItemProvider,
                            public IGridProvider,
                            public IGridItemProvider,
                            public ITableProvider,
                            public ITableItemProvider,
                            public IScrollItemProvider,
                            public IWindowProvider {
public:
    static Microsoft::WRL::ComPtr<AccessElement> make(std::shared_ptr<AccessLink> link, const AccessTarget& target);
    AccessElement(const AccessElement&) = delete;
    AccessElement& operator=(const AccessElement&) = delete;

    const AccessTarget& target() const { return target_; }
    // Takes hold of it, unless its last holder is letting go of it at this moment.
    bool holdIfAlive();
    IRawElementProviderSimple* simple() { return this; }

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override;
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;

    // IRawElementProviderSimple
    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* out) override;
    IFACEMETHODIMP GetPatternProvider(PATTERNID pattern, IUnknown** out) override;
    IFACEMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* out) override;
    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override;

    // IRawElementProviderFragment
    IFACEMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override;
    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** out) override;
    IFACEMETHODIMP get_BoundingRectangle(UiaRect* out) override;
    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override;
    IFACEMETHODIMP SetFocus() override;
    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override;

    // IRawElementProviderFragmentRoot, IRawElementProviderHwndOverride: of the window itself only
    IFACEMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override;
    IFACEMETHODIMP GetFocus(IRawElementProviderFragment** out) override;
    IFACEMETHODIMP GetOverrideProviderForHwnd(HWND window, IRawElementProviderSimple** out) override;

    // IInvokeProvider, IToggleProvider, IValueProvider, IExpandCollapseProvider
    IFACEMETHODIMP Invoke() override;
    IFACEMETHODIMP Toggle() override;
    IFACEMETHODIMP get_ToggleState(ToggleState* out) override;
    IFACEMETHODIMP SetValue(LPCWSTR text) override;
    IFACEMETHODIMP get_Value(BSTR* out) override;
    IFACEMETHODIMP get_IsReadOnly(BOOL* out) override;
    IFACEMETHODIMP Expand() override;
    IFACEMETHODIMP Collapse() override;
    IFACEMETHODIMP get_ExpandCollapseState(ExpandCollapseState* out) override;

    // ISelectionProvider, ISelectionItemProvider
    IFACEMETHODIMP GetSelection(SAFEARRAY** out) override;
    IFACEMETHODIMP get_CanSelectMultiple(BOOL* out) override;
    IFACEMETHODIMP get_IsSelectionRequired(BOOL* out) override;
    IFACEMETHODIMP Select() override;
    IFACEMETHODIMP AddToSelection() override;
    IFACEMETHODIMP RemoveFromSelection() override;
    IFACEMETHODIMP get_IsSelected(BOOL* out) override;
    IFACEMETHODIMP get_SelectionContainer(IRawElementProviderSimple** out) override;

    // IGridProvider, IGridItemProvider, ITableProvider, ITableItemProvider
    IFACEMETHODIMP GetItem(int row, int column, IRawElementProviderSimple** out) override;
    IFACEMETHODIMP get_RowCount(int* out) override;
    IFACEMETHODIMP get_ColumnCount(int* out) override;
    IFACEMETHODIMP get_Row(int* out) override;
    IFACEMETHODIMP get_Column(int* out) override;
    IFACEMETHODIMP get_RowSpan(int* out) override;
    IFACEMETHODIMP get_ColumnSpan(int* out) override;
    IFACEMETHODIMP get_ContainingGrid(IRawElementProviderSimple** out) override;
    IFACEMETHODIMP GetRowHeaders(SAFEARRAY** out) override;
    IFACEMETHODIMP GetColumnHeaders(SAFEARRAY** out) override;
    IFACEMETHODIMP get_RowOrColumnMajor(RowOrColumnMajor* out) override;
    IFACEMETHODIMP GetRowHeaderItems(SAFEARRAY** out) override;
    IFACEMETHODIMP GetColumnHeaderItems(SAFEARRAY** out) override;

    // IScrollItemProvider, IWindowProvider
    IFACEMETHODIMP ScrollIntoView() override;
    IFACEMETHODIMP SetVisualState(WindowVisualState state) override;
    IFACEMETHODIMP Close() override;
    IFACEMETHODIMP WaitForInputIdle(int milliseconds, BOOL* out) override;
    IFACEMETHODIMP get_CanMaximize(BOOL* out) override;
    IFACEMETHODIMP get_CanMinimize(BOOL* out) override;
    IFACEMETHODIMP get_IsModal(BOOL* out) override;
    IFACEMETHODIMP get_WindowVisualState(WindowVisualState* out) override;
    IFACEMETHODIMP get_WindowInteractionState(WindowInteractionState* out) override;
    IFACEMETHODIMP get_IsTopmost(BOOL* out) override;

private:
    AccessElement(std::shared_ptr<AccessLink> link, const AccessTarget& target);
    ~AccessElement();

    HRESULT state(AccessState& out) const;
    HWND native() const;
    HRESULT act(PartAction what) const;
    HRESULT headings(SAFEARRAY** out) const;
    // Hands out the element for what was found; nothing found: null, which is an answer as well.
    template <class Interface>
    HRESULT give(const std::optional<AccessTarget>& found, Interface** out) const;
    HRESULT give(const std::vector<AccessTarget>& found, SAFEARRAY** out) const;

    const std::shared_ptr<AccessLink> link_;
    const AccessTarget target_;
    std::atomic<ULONG> holders_{1};
};

}   // namespace ui
