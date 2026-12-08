// Original Cell Framework implementation; see LICENSE.
// Drives a Cell editor through the real UI Automation client API, as a
// screen reader would: tree, names, control types, values, and actions.
// The client runs on its own thread while the GUI thread pumps messages,
// exactly as with an out-of-process reader such as Narrator or NVDA.
#include <cell/ui.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace ui = cell::ui;
using Role = ui::ControlInfo::Role;

namespace {
struct Panel final : ui::Editor {
    std::atomic<double> gain{-6};
    std::atomic<bool> bypass{};
    std::vector<ui::ControlInfo> list;
    void paint(ui::Canvas& canvas, ui::Rect bounds) override { canvas.fill(bounds, ui::Color{0xff202830}); }
    bool pointer(const ui::PointerEvent&) override { return false; }
    const char* title() const noexcept override { return "Cell Accessibility Test"; }
    std::span<const ui::ControlInfo> controls() const noexcept override { return list; }
    bool tick() override { rebuild(); return false; }
    void rebuild() {
        list.clear();
        ui::ControlInfo slider;
        slider.identity = 10; slider.role = Role::slider; slider.bounds = {20, 20, 60, 60};
        slider.accessibleName = "Gain"; slider.unit = "dB"; slider.valueText = std::to_string(int(gain.load())) + " dB";
        slider.hasValue = true; slider.value = gain; slider.minimum = -60; slider.maximum = 12;
        list.push_back(slider);
        ui::ControlInfo toggle;
        toggle.identity = 11; toggle.role = Role::button; toggle.bounds = {100, 20, 60, 24};
        toggle.accessibleName = "Bypass"; toggle.hasValue = true; toggle.value = bypass ? 1 : 0;
        list.push_back(toggle);
    }
    bool accessibleAction(std::uint64_t id, ui::AccessibleAction action, double value) override {
        if (id == 10 && action == ui::AccessibleAction::setValue) { gain = value; return true; }
        if (id == 11 && action == ui::AccessibleAction::activate) { bypass = !bypass; return true; }
        return action == ui::AccessibleAction::focus;
    }
};

void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
std::string narrow(BSTR text) {
    if (!text) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string result(std::size_t(std::max(1, length)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
    result.resize(std::size_t(std::max(1, length)) - 1);
    return result;
}
template <class T> struct Ref {
    T* p{};
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    Ref(Ref&& other) noexcept : p(other.p) { other.p = nullptr; }
    ~Ref() { if (p) p->Release(); }
    T** put() { if (p) { p->Release(); p = nullptr; } return &p; }
    T* operator->() const { return p; }
};

// Runs on the client thread.
void client(HWND window, Panel& panel, std::string& failure) {
    try {
        need(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "COM initialization failed");
        struct Uninitialize { ~Uninitialize() { CoUninitialize(); } } uninitialize;
        Ref<IUIAutomation> automation;
        need(SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                                        reinterpret_cast<void**>(automation.put()))), "UI Automation is unavailable");
        Ref<IUIAutomationElement> root;
        need(SUCCEEDED(automation->ElementFromHandle(window, root.put())) && root.p, "no element for the editor window");
        Ref<IUIAutomationCondition> all;
        automation->CreateTrueCondition(all.put());
        Ref<IUIAutomationElementArray> children;
        need(SUCCEEDED(root->FindAll(TreeScope_Children, all.p, children.put())) && children.p, "the editor exposes no children");
        int count{};
        children->get_Length(&count);
        need(count == 2, "expected two controls, found " + std::to_string(count));
        std::map<std::string, IUIAutomationElement*> byName;
        std::vector<Ref<IUIAutomationElement>> keep;
        keep.resize(std::size_t(count));
        for (int i = 0; i < count; ++i) {
            children->GetElement(i, keep[std::size_t(i)].put());
            BSTR name{};
            keep[std::size_t(i)]->get_CurrentName(&name);
            byName[narrow(name)] = keep[std::size_t(i)].p;
            SysFreeString(name);
        }
        need(byName.contains("Gain") && byName.contains("Bypass"), "control names are not exposed");
        CONTROLTYPEID type{};
        byName["Gain"]->get_CurrentControlType(&type);
        need(type == UIA_SliderControlTypeId, "the slider is not a UIA slider");
        byName["Bypass"]->get_CurrentControlType(&type);
        need(type == UIA_ButtonControlTypeId, "the toggle is not a UIA button");

        Ref<IUIAutomationValuePattern> value;
        need(SUCCEEDED(byName["Gain"]->GetCurrentPatternAs(UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern), reinterpret_cast<void**>(value.put()))) && value.p,
             "the slider has no Value pattern");
        BSTR text{};
        value->get_CurrentValue(&text);
        need(narrow(text) == "-6 dB", "value text is '" + narrow(text) + "'");
        SysFreeString(text);

        Ref<IUIAutomationRangeValuePattern> range;
        need(SUCCEEDED(byName["Gain"]->GetCurrentPatternAs(UIA_RangeValuePatternId, __uuidof(IUIAutomationRangeValuePattern), reinterpret_cast<void**>(range.put()))) && range.p,
             "the slider has no RangeValue pattern");
        double minimum{}, maximum{};
        range->get_CurrentMinimum(&minimum);
        range->get_CurrentMaximum(&maximum);
        need(minimum == -60 && maximum == 12, "the slider range is wrong");
        need(FAILED(range->SetValue(40)), "an out-of-range value must be refused");
        need(SUCCEEDED(range->SetValue(-20)), "RangeValue.SetValue failed");
        BSTR typed = SysAllocString(L"-12.5 dB");
        need(SUCCEEDED(value->SetValue(typed)), "Value.SetValue failed");
        SysFreeString(typed);

        Ref<IUIAutomationTogglePattern> toggle;
        need(SUCCEEDED(byName["Bypass"]->GetCurrentPatternAs(UIA_TogglePatternId, __uuidof(IUIAutomationTogglePattern), reinterpret_cast<void**>(toggle.put()))) && toggle.p,
             "the toggle has no Toggle pattern");
        need(SUCCEEDED(toggle->Toggle()), "Toggle failed");

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((panel.gain != -12.5 || !panel.bypass) && std::chrono::steady_clock::now() < deadline) Sleep(10);
        need(panel.gain == -12.5, "typed and range values did not reach the editor (gain " + std::to_string(panel.gain.load()) + ")");
        need(panel.bypass, "Toggle did not reach the editor");

        // The snapshot refreshes on the editor's frame timer.
        ToggleState state = ToggleState_Off;
        while (std::chrono::steady_clock::now() < deadline) {
            toggle->get_CurrentToggleState(&state);
            if (state == ToggleState_On) break;
            Sleep(10);
        }
        need(state == ToggleState_On, "the toggle state was not updated");

        RECT bounds{};
        byName["Gain"]->get_CurrentBoundingRectangle(&bounds);
        POINT origin{0, 0};
        ClientToScreen(window, &origin);
        need(bounds.left == origin.x + 20 && bounds.top == origin.y + 20 && bounds.right - bounds.left == 60, "control bounds are not in screen pixels");
    } catch (const std::exception& error) {
        failure = error.what();
    }
}
} // namespace

int main() {
    try {
        const auto parent = CreateWindowExW(0, L"STATIC", L"Cell accessibility host", WS_POPUP | WS_VISIBLE, 0, 0, 400, 300,
                                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        need(parent != nullptr, "could not create the host window");
        Panel panel;
        panel.rebuild();
        ui::Window window(panel);
        need(window.open(std::uintptr_t(parent), 300, 200), "window open failed");
        window.show(true);
        const auto handle = reinterpret_cast<HWND>(window.nativeHandle());
        std::string failure;
        std::atomic<bool> done{};
        std::thread worker([&] { client(handle, panel, failure); done = true; });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        MSG message{};
        while (!done && std::chrono::steady_clock::now() < deadline) {
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
            Sleep(5);
        }
        if (!done) { failure = "the UI Automation client timed out"; worker.detach(); }
        else worker.join();
        window.close();
        DestroyWindow(parent);
        ui::shutdownNativePlatformServices();
        need(failure.empty(), failure);
        std::cout << "PASS UI Automation: tree, names, control types, value text, range, SetValue, Toggle, bounds\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
