// Original Cell Framework implementation; see LICENSE.
// UI Automation provider. UI Automation calls providers on its own worker
// threads, never only on the GUI thread, so:
//  * elements read immutable AccessibilityModel snapshots and never touch
//    the editor;
//  * actions are queued and a private message wakes the GUI thread, which
//    performs them against the editor;
//  * events are raised from the GUI thread after each refresh.
// UIAutomationCore.dll is loaded at runtime, so plug-ins link nothing new.
#include "uia_bridge.hpp"
#include "accessibility.hpp"
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>

namespace cell::ui::detail {
namespace {

struct Api {
    HMODULE library{};
    decltype(&::UiaReturnRawElementProvider) returnProvider{};
    decltype(&::UiaHostProviderFromHwnd) hostProvider{};
    decltype(&::UiaRaiseAutomationEvent) raiseEvent{};
    decltype(&::UiaRaiseAutomationPropertyChangedEvent) raiseProperty{};
    decltype(&::UiaRaiseStructureChangedEvent) raiseStructure{};
    decltype(&::UiaClientsAreListening) listening{};
    decltype(&::UiaDisconnectProvider) disconnect{};  // Windows 8+
    // Windows 10 1709+. Declared here: older SDK and MinGW headers lack it.
    using Notify = HRESULT(WINAPI*)(IRawElementProviderSimple*, int kind, int processing, BSTR text, BSTR activity);
    Notify notify{};
    template <class F> void load(F& target, const char* name) {
        target = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(library, name)));
    }
    Api() {
        library = LoadLibraryW(L"UIAutomationCore.dll");
        if (!library) return;
        load(returnProvider, "UiaReturnRawElementProvider");
        load(hostProvider, "UiaHostProviderFromHwnd");
        load(raiseEvent, "UiaRaiseAutomationEvent");
        load(raiseProperty, "UiaRaiseAutomationPropertyChangedEvent");
        load(raiseStructure, "UiaRaiseStructureChangedEvent");
        load(listening, "UiaClientsAreListening");
        load(disconnect, "UiaDisconnectProvider");
        load(notify, "UiaRaiseNotificationEvent");
    }
    bool usable() const noexcept { return returnProvider && hostProvider && raiseEvent && raiseProperty && raiseStructure && listening; }
};
// UIAutomationCore.dll stays loaded for the life of the process.
const Api& api() {
    static const Api value;
    return value;
}

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring result(std::size_t(std::max(0, length)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), result.data(), length);
    return result;
}
std::string narrow(const wchar_t* text) {
    if (!text || !*text) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string result(std::size_t(std::max(1, length)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
    result.resize(std::size_t(std::max(1, length)) - 1);
    return result;
}
// GetFocus() only describes the calling thread; UI Automation calls in on
// its own threads, so ask about the window's GUI thread instead.
bool windowHasFocus(HWND window) {
    GUITHREADINFO info{};
    info.cbSize = sizeof info;
    return GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info) && info.hwndFocus == window;
}
void setString(VARIANT* out, const std::string& text) {
    out->vt = VT_BSTR;
    out->bstrVal = SysAllocString(wide(text).c_str());
}

} // namespace

struct UiaBridge::Shared {
    HWND window{};
    UINT wake{};
    AccessibilityModel model;
    std::atomic<bool> alive{true};
    std::atomic<bool> connected{};
    IRawElementProviderSimple* root{};  // owned reference, GUI thread only
    std::mutex rootMutex;               // guards `root` for worker threads
};

namespace {
using Shared = UiaBridge::Shared;

// Shared lifetime for COM objects: atomic reference count, delete at zero.
template <class Self> struct RefCounted {
    std::atomic<ULONG> references{1};
    ULONG add() noexcept { return ++references; }
    ULONG release() noexcept {
        const ULONG left = --references;
        if (!left) delete static_cast<Self*>(this);
        return left;
    }
};

class Root;

// One control. Objects are cheap and created per request; UI Automation
// identifies elements by runtime ID, not by object address.
class Element final : public IRawElementProviderSimple, public IRawElementProviderFragment, public IRangeValueProvider,
                      public IValueProvider, public IInvokeProvider, public IToggleProvider, public ISelectionItemProvider,
                      private RefCounted<Element> {
public:
    Element(std::shared_ptr<Shared> shared, std::uint64_t identity) : shared_(std::move(shared)), identity_(identity) {}
    friend struct RefCounted<Element>;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IRawElementProviderSimple)) *out = static_cast<IRawElementProviderSimple*>(this);
        else if (id == __uuidof(IRawElementProviderFragment)) *out = static_cast<IRawElementProviderFragment*>(this);
        else if (id == __uuidof(IRangeValueProvider)) *out = static_cast<IRangeValueProvider*>(this);
        else if (id == __uuidof(IValueProvider)) *out = static_cast<IValueProvider*>(this);
        else if (id == __uuidof(IInvokeProvider)) *out = static_cast<IInvokeProvider*>(this);
        else if (id == __uuidof(IToggleProvider)) *out = static_cast<IToggleProvider*>(this);
        else if (id == __uuidof(ISelectionItemProvider)) *out = static_cast<ISelectionItemProvider*>(this);
        else return E_NOINTERFACE;
        add();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add(); }
    ULONG STDMETHODCALLTYPE Release() override { return release(); }

    // IRawElementProviderSimple
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* out) override {
        if (!out) return E_POINTER;
        *out = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pattern, IUnknown** out) override;
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT* out) override;
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return S_OK;
    }

    // IRawElementProviderFragment
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override;
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override;
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* out) override;
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override { return request(AccessibleAction::focus); }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** out) override;

    // IRangeValueProvider
    HRESULT STDMETHODCALLTYPE SetValue(double value) override {
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        if (!node.enabled) return UIA_E_ELEMENTNOTENABLED;
        if (!node.hasRange || !std::isfinite(value) || value < node.minimum || value > node.maximum) return E_INVALIDARG;
        return request(AccessibleAction::setValue, value);
    }
    HRESULT STDMETHODCALLTYPE get_Value(double* out) override { return read(out, [](const AccessibleNode& n) { return n.current; }); }
    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* out) override {
        if (!out) return E_POINTER;
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        *out = node.enabled ? FALSE : TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Maximum(double* out) override { return read(out, [](const AccessibleNode& n) { return n.maximum; }); }
    HRESULT STDMETHODCALLTYPE get_Minimum(double* out) override { return read(out, [](const AccessibleNode& n) { return n.minimum; }); }
    HRESULT STDMETHODCALLTYPE get_LargeChange(double* out) override { return read(out, [](const AccessibleNode& n) { return (n.maximum - n.minimum) / 10; }); }
    HRESULT STDMETHODCALLTYPE get_SmallChange(double* out) override { return read(out, [](const AccessibleNode& n) { return (n.maximum - n.minimum) / 100; }); }

    // IValueProvider (text value of sliders and text fields)
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR text) override {
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        if (!node.enabled) return UIA_E_ELEMENTNOTENABLED;
        const auto value = parseAccessibleValue(node, narrow(text));
        if (!value) return E_INVALIDARG;
        return request(AccessibleAction::setValue, *value);
    }
    HRESULT STDMETHODCALLTYPE get_Value(BSTR* out) override {
        if (!out) return E_POINTER;
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        *out = SysAllocString(wide(node.value).c_str());
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    // IInvokeProvider, IToggleProvider, ISelectionItemProvider
    HRESULT STDMETHODCALLTYPE Invoke() override { return activate(); }
    HRESULT STDMETHODCALLTYPE Toggle() override { return activate(); }
    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* out) override {
        if (!out) return E_POINTER;
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        *out = node.checked ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Select() override {
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        return node.checked ? S_OK : activate();
    }
    HRESULT STDMETHODCALLTYPE AddToSelection() override { return Select(); }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }
    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* out) override {
        if (!out) return E_POINTER;
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        *out = node.checked ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return S_OK;
    }

    static IRawElementProviderFragment* make(const std::shared_ptr<Shared>& shared, std::uint64_t identity) {
        return static_cast<IRawElementProviderFragment*>(new Element(shared, identity));
    }

private:
    HRESULT current(AccessibleNode& node) const {
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto snapshot = shared_->model.snapshot();
        const auto* found = snapshot ? snapshot->find(identity_) : nullptr;
        if (!found) return UIA_E_ELEMENTNOTAVAILABLE;
        node = *found;
        return S_OK;
    }
    template <class Read> HRESULT read(double* out, Read value) const {
        if (!out) return E_POINTER;
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        *out = value(node);
        return S_OK;
    }
    HRESULT activate() {
        AccessibleNode node;
        if (const auto status = current(node); FAILED(status)) return status;
        if (!node.enabled) return UIA_E_ELEMENTNOTENABLED;
        return request(AccessibleAction::activate);
    }
    HRESULT request(AccessibleAction action, double value = 0) {
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        shared_->model.request(identity_, action, value);
        // Asynchronous by design: a screen reader must never wait on, or
        // deadlock against, the host's GUI thread.
        PostMessageW(shared_->window, shared_->wake, 0, 0);
        return S_OK;
    }

    std::shared_ptr<Shared> shared_;
    std::uint64_t identity_;
};

// The editor itself: hosts the controls, answers hit tests and focus.
class Root final : public IRawElementProviderSimple, public IRawElementProviderFragment, public IRawElementProviderFragmentRoot,
                   private RefCounted<Root> {
public:
    explicit Root(std::shared_ptr<Shared> shared) : shared_(std::move(shared)) {}
    friend struct RefCounted<Root>;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IRawElementProviderSimple)) *out = static_cast<IRawElementProviderSimple*>(this);
        else if (id == __uuidof(IRawElementProviderFragment)) *out = static_cast<IRawElementProviderFragment*>(this);
        else if (id == __uuidof(IRawElementProviderFragmentRoot)) *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        else return E_NOINTERFACE;
        add();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add(); }
    ULONG STDMETHODCALLTYPE Release() override { return release(); }

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* out) override {
        if (!out) return E_POINTER;
        *out = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT* out) override {
        if (!out) return E_POINTER;
        out->vt = VT_EMPTY;
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto snapshot = shared_->model.snapshot();
        switch (property) {
        case UIA_ControlTypePropertyId: out->vt = VT_I4; out->lVal = UIA_PaneControlTypeId; break;
        case UIA_NamePropertyId: if (snapshot) setString(out, snapshot->title); break;
        case UIA_FrameworkIdPropertyId: setString(out, "Cell"); break;
        case UIA_ClassNamePropertyId: setString(out, "CellEditor"); break;
        case UIA_IsKeyboardFocusablePropertyId: out->vt = VT_BOOL; out->boolVal = VARIANT_TRUE; break;
        default: break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        return api().hostProvider(shared_->window, out);
    }

    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto snapshot = shared_->model.snapshot();
        if (!snapshot || snapshot->nodes.empty()) return S_OK;
        if (direction == NavigateDirection_FirstChild) *out = Element::make(shared_, snapshot->nodes.front().identity);
        else if (direction == NavigateDirection_LastChild) *out = Element::make(shared_, snapshot->nodes.back().identity);
        return S_OK;  // the host window provider supplies parent and siblings
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;  // the HWND provider supplies the root's runtime ID
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* out) override {
        if (!out) return E_POINTER;
        *out = {};  // likewise taken from the HWND
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        PostMessageW(shared_->window, shared_->wake, 1, 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** out) override {
        if (!out) return E_POINTER;
        *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        add();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto snapshot = shared_->model.snapshot();
        if (!snapshot) return S_OK;
        POINT point{LONG(std::lround(x)), LONG(std::lround(y))};
        ScreenToClient(shared_->window, &point);
        const auto* node = snapshot->hitTest({point.x / snapshot->contentScale, point.y / snapshot->contentScale});
        if (node) *out = Element::make(shared_, node->identity);
        else { *out = static_cast<IRawElementProviderFragment*>(this); add(); }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto snapshot = shared_->model.snapshot();
        if (snapshot && snapshot->focused) *out = Element::make(shared_, snapshot->focused);
        return S_OK;
    }

private:
    std::shared_ptr<Shared> shared_;
};

IRawElementProviderSimple* rootOf(const std::shared_ptr<Shared>& shared) {
    std::lock_guard lock(shared->rootMutex);
    if (shared->root) shared->root->AddRef();
    return shared->root;
}

HRESULT Element::get_FragmentRoot(IRawElementProviderFragmentRoot** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    auto* root = rootOf(shared_);
    if (!root) return UIA_E_ELEMENTNOTAVAILABLE;
    const auto result = root->QueryInterface(__uuidof(IRawElementProviderFragmentRoot), reinterpret_cast<void**>(out));
    root->Release();
    return result;
}

HRESULT Element::Navigate(NavigateDirection direction, IRawElementProviderFragment** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
    if (direction == NavigateDirection_Parent) {
        auto* root = rootOf(shared_);
        if (!root) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto result = root->QueryInterface(__uuidof(IRawElementProviderFragment), reinterpret_cast<void**>(out));
        root->Release();
        return result;
    }
    const auto snapshot = shared_->model.snapshot();
    const auto index = snapshot ? snapshot->indexOf(identity_) : -1;
    if (index < 0) return UIA_E_ELEMENTNOTAVAILABLE;
    std::ptrdiff_t target = -1;
    if (direction == NavigateDirection_NextSibling) target = index + 1;
    else if (direction == NavigateDirection_PreviousSibling) target = index - 1;
    if (target >= 0 && target < std::ptrdiff_t(snapshot->nodes.size())) *out = make(shared_, snapshot->nodes[std::size_t(target)].identity);
    return S_OK;  // controls have no children of their own
}

HRESULT Element::GetRuntimeId(SAFEARRAY** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!shared_->alive) return UIA_E_ELEMENTNOTAVAILABLE;
    // UiaAppendRuntimeId makes the ID unique per HWND; the identity follows.
    const int parts[]{UiaAppendRuntimeId, int(std::uint32_t(identity_)), int(std::uint32_t(identity_ >> 32))};
    auto* array = SafeArrayCreateVector(VT_I4, 0, 3);
    if (!array) return E_OUTOFMEMORY;
    for (LONG i = 0; i < 3; ++i) SafeArrayPutElement(array, &i, const_cast<int*>(&parts[i]));
    *out = array;
    return S_OK;
}

HRESULT Element::get_BoundingRectangle(UiaRect* out) {
    if (!out) return E_POINTER;
    *out = {};
    AccessibleNode node;
    if (const auto status = current(node); FAILED(status)) return status;
    const auto snapshot = shared_->model.snapshot();
    const double scale = snapshot ? snapshot->contentScale : 1;
    // Logical editor units -> client pixels -> screen pixels.
    POINT origin{0, 0};
    ClientToScreen(shared_->window, &origin);
    out->left = origin.x + node.bounds.x * scale;
    out->top = origin.y + node.bounds.y * scale;
    out->width = node.bounds.width * scale;
    out->height = node.bounds.height * scale;
    return S_OK;
}

HRESULT Element::GetPatternProvider(PATTERNID pattern, IUnknown** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    AccessibleNode node;
    if (const auto status = current(node); FAILED(status)) return status;
    IUnknown* provider = nullptr;
    switch (pattern) {
    case UIA_RangeValuePatternId: if (node.hasRange) provider = static_cast<IRangeValueProvider*>(this); break;
    case UIA_ValuePatternId:
        if (node.role == ControlInfo::Role::slider || node.role == ControlInfo::Role::textbox) provider = static_cast<IValueProvider*>(this);
        break;
    case UIA_InvokePatternId: if (node.role == ControlInfo::Role::button && !node.checkable) provider = static_cast<IInvokeProvider*>(this); break;
    case UIA_TogglePatternId: if (node.role == ControlInfo::Role::button && node.checkable) provider = static_cast<IToggleProvider*>(this); break;
    case UIA_SelectionItemPatternId: if (node.role == ControlInfo::Role::choice) provider = static_cast<ISelectionItemProvider*>(this); break;
    default: break;
    }
    if (provider) { provider->AddRef(); *out = provider; }
    return S_OK;
}

HRESULT Element::GetPropertyValue(PROPERTYID property, VARIANT* out) {
    if (!out) return E_POINTER;
    out->vt = VT_EMPTY;
    AccessibleNode node;
    if (const auto status = current(node); FAILED(status)) return status;
    const auto boolean = [&](bool value) { out->vt = VT_BOOL; out->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE; };
    switch (property) {
    case UIA_ControlTypePropertyId: {
        out->vt = VT_I4;
        switch (node.role) {
        case ControlInfo::Role::slider: out->lVal = UIA_SliderControlTypeId; break;
        case ControlInfo::Role::textbox: out->lVal = UIA_EditControlTypeId; break;
        case ControlInfo::Role::button: out->lVal = UIA_ButtonControlTypeId; break;
        case ControlInfo::Role::choice: out->lVal = UIA_RadioButtonControlTypeId; break;
        case ControlInfo::Role::group: out->lVal = UIA_GroupControlTypeId; break;
        }
        break;
    }
    case UIA_NamePropertyId: setString(out, node.name); break;
    case UIA_AutomationIdPropertyId: setString(out, std::to_string(identity_)); break;
    case UIA_FrameworkIdPropertyId: setString(out, "Cell"); break;
    case UIA_IsEnabledPropertyId: boolean(node.enabled); break;
    case UIA_IsKeyboardFocusablePropertyId: boolean(node.role != ControlInfo::Role::group); break;
    case UIA_HasKeyboardFocusPropertyId: boolean(node.focused && windowHasFocus(shared_->window)); break;
    case UIA_IsControlElementPropertyId: case UIA_IsContentElementPropertyId: boolean(true); break;
    case UIA_IsOffscreenPropertyId: boolean(!IsWindowVisible(shared_->window)); break;
    case UIA_ProviderDescriptionPropertyId: setString(out, "Cell Framework editor control"); break;
    default: break;
    }
    return S_OK;
}

} // namespace

UiaBridge::UiaBridge(HWND window, UINT wake) : shared_(std::make_shared<Shared>()) {
    shared_->window = window;
    shared_->wake = wake;
}

UiaBridge::~UiaBridge() { detach(); }

bool UiaBridge::active() const noexcept { return shared_->connected; }

LRESULT UiaBridge::getObject(WPARAM w, LPARAM l, bool& handled, const Editor& editor, double contentScale) {
    handled = false;
    if (static_cast<long>(l) != UiaRootObjectId || !shared_->alive || !api().usable()) return 0;
    // The first client must see the controls immediately, not after the
    // next frame timer.
    if (!shared_->model.snapshot()) shared_->model.refresh(editor, contentScale);
    IRawElementProviderSimple* root;
    {
        std::lock_guard lock(shared_->rootMutex);
        if (!shared_->root) shared_->root = static_cast<IRawElementProviderSimple*>(new Root(shared_));
        root = shared_->root;
        root->AddRef();
    }
    shared_->connected = true;
    handled = true;
    const auto result = api().returnProvider(shared_->window, w, l, root);
    root->Release();
    return result;
}

void UiaBridge::update(const Editor& editor, double contentScale) {
    if (!shared_->connected || !shared_->alive) return;
    const auto events = shared_->model.refresh(editor, contentScale);
    if (events.empty() || !api().listening()) return;
    IRawElementProviderSimple* root = rootOf(shared_);
    if (!root) return;
    const auto snapshot = shared_->model.snapshot();
    for (const auto& event : events) {
        if (event.change == AccessibilityChange::structure) {
            api().raiseStructure(root, StructureChangeType_ChildrenInvalidated, nullptr, 0);
            continue;
        }
        if (!event.identity) {
            if (event.change == AccessibilityChange::name) {
                VARIANT before{}, after{};
                setString(&after, snapshot->title);
                api().raiseProperty(root, UIA_NamePropertyId, before, after);
                VariantClear(&after);
            }
            continue;
        }
        const auto* node = snapshot->find(event.identity);
        if (!node) continue;
        auto* element = Element::make(shared_, node->identity);
        IRawElementProviderSimple* simple{};
        element->QueryInterface(__uuidof(IRawElementProviderSimple), reinterpret_cast<void**>(&simple));
        element->Release();
        VARIANT before{}, after{};
        switch (event.change) {
        case AccessibilityChange::focus:
            if (windowHasFocus(shared_->window)) api().raiseEvent(simple, UIA_AutomationFocusChangedEventId);
            break;
        case AccessibilityChange::value:
            setString(&after, node->value);
            api().raiseProperty(simple, UIA_ValueValuePropertyId, before, after);
            VariantClear(&after);
            if (node->hasRange) {
                after.vt = VT_R8; after.dblVal = node->current;
                api().raiseProperty(simple, UIA_RangeValueValuePropertyId, before, after);
            }
            if (node->checkable) {
                after.vt = VT_I4;
                after.lVal = node->checked ? ToggleState_On : ToggleState_Off;
                api().raiseProperty(simple, node->role == ControlInfo::Role::choice ? UIA_SelectionItemIsSelectedPropertyId : UIA_ToggleToggleStatePropertyId,
                                    before, after);
            }
            break;
        case AccessibilityChange::name:
            setString(&after, node->name);
            api().raiseProperty(simple, UIA_NamePropertyId, before, after);
            VariantClear(&after);
            break;
        case AccessibilityChange::state:
            after.vt = VT_BOOL; after.boolVal = node->enabled ? VARIANT_TRUE : VARIANT_FALSE;
            api().raiseProperty(simple, UIA_IsEnabledPropertyId, before, after);
            break;
        case AccessibilityChange::bounds:
        case AccessibilityChange::structure:
            break;
        }
        if (simple) simple->Release();
    }
    root->Release();
}

bool UiaBridge::announce(const Editor::Announcement& message) {
    // Only while a client is connected and listening: no screen reader, nothing to say.
    if (!shared_->connected || !shared_->alive || !api().notify || !api().listening()) return false;
    IRawElementProviderSimple* root = rootOf(shared_);
    if (!root) return false;
    // NotificationKind_Other = 4. Polite: NotificationProcessing_All (2),
    // spoken in turn. Assertive: ImportantMostRecent (1), interrupts.
    const auto text = wide(message.text);
    BSTR spoken = SysAllocStringLen(text.data(), UINT(text.size()));
    BSTR activity = SysAllocString(L"cell.announcement");
    const HRESULT result = api().notify(root, 4, message.politeness == Editor::Politeness::assertive ? 1 : 2, spoken, activity);
    SysFreeString(spoken);
    SysFreeString(activity);
    root->Release();
    return SUCCEEDED(result);
}

void UiaBridge::perform(Editor& editor, double contentScale) {
    if (!shared_->alive) return;
    if (shared_->model.drain(editor)) update(editor, contentScale);
}

void UiaBridge::detach() {
    if (!shared_->alive.exchange(false)) return;
    IRawElementProviderSimple* root;
    {
        std::lock_guard lock(shared_->rootMutex);
        root = shared_->root;
        shared_->root = nullptr;
    }
    if (root) {
        // Tell UI Automation the window no longer serves a provider, then
        // drop client references so no call outlives the editor.
        if (api().returnProvider) api().returnProvider(shared_->window, 0, 0, nullptr);
        if (api().disconnect) api().disconnect(root);
        root->Release();
    }
    shared_->model.reset();
    shared_->connected = false;
}

} // namespace cell::ui::detail
