// Original Cell Framework implementation; see LICENSE.
// macOS native UI contracts: Metal presentation (pixel-exact uploads, window
// backend and partial frames) and the NSAccessibility interface VoiceOver
// uses (children, roles, labels, values, ranges, actions, hit testing).
#include <cell/ui.hpp>
#include "presentation.hpp"
#include "presenter_metal.hpp"
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ui = cell::ui;
namespace detail = cell::ui::detail;
using Role = ui::ControlInfo::Role;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Panel final : ui::Editor {
    double gain = -6, level = 0.25;
    bool bypass{};
    std::vector<ui::ControlInfo> list;
    ui::Rect meter{200, 20, 20, 120};
    void paint(ui::Canvas& canvas, ui::Rect bounds) override {
        canvas.gradient(bounds, ui::Color{0xff1d2733}, ui::Color{0xff0b0f14});
        canvas.rounded({20.5, 20.5, 120, 60}, 7, ui::Color{0xff2a78cf});
        canvas.text({24, 120}, "Cell", 14, ui::Color{0xffe6edf3});
        canvas.fill(meter, ui::Color{0xff222b36});
        const double height = meter.height * level;
        canvas.fill({meter.x + 2, meter.y + meter.height - height, meter.width - 4, height}, ui::Color{0xff38d36b});
    }
    bool pointer(const ui::PointerEvent&) override { return false; }
    const char* title() const noexcept override { return "Cell macOS Test"; }
    ui::Point preferredSize() const noexcept override { return {300, 200}; }
    std::span<const ui::ControlInfo> controls() const noexcept override { return list; }
    bool tick() override { rebuild(); return false; }
    void rebuild() {
        list.clear();
        ui::ControlInfo slider;
        slider.identity = 10; slider.role = Role::slider; slider.bounds = {20, 20, 60, 60};
        slider.accessibleName = "Gain"; slider.unit = "dB"; slider.valueText = std::to_string(int(gain)) + " dB";
        slider.hasValue = true; slider.value = gain; slider.minimum = -60; slider.maximum = 12;
        list.push_back(slider);
        ui::ControlInfo toggle;
        toggle.identity = 11; toggle.role = Role::button; toggle.bounds = {100, 20, 60, 24};
        toggle.accessibleName = "Bypass"; toggle.hasValue = true; toggle.value = bypass ? 1 : 0;
        list.push_back(toggle);
    }
    bool accessibleAction(std::uint64_t id, ui::AccessibleAction action, double value) override {
        if (id == 10 && action == ui::AccessibleAction::setValue) { gain = value; rebuild(); return true; }
        if (id == 10 && action == ui::AccessibleAction::increment) { gain += 1; rebuild(); return true; }
        if (id == 11 && action == ui::AccessibleAction::activate) { bypass = !bypass; rebuild(); return true; }
        return action == ui::AccessibleAction::focus;
    }
};

std::vector<std::uint32_t> copyPixels(const ui::Surface& surface) {
    std::vector<std::uint32_t> pixels(std::size_t(surface.width()) * std::size_t(surface.height()));
    for (int y = 0; y < surface.height(); ++y)
        std::memcpy(pixels.data() + std::size_t(y) * std::size_t(surface.width()),
                    static_cast<const std::byte*>(surface.pixels()) + std::ptrdiff_t(y) * surface.stride(), std::size_t(surface.width()) * 4);
    return pixels;
}

void pump(ui::Window& window) {
    window.poll();
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(window.nativeHandle());
    [view displayIfNeeded];
    [CATransaction flush];
}

bool metalPresenterUploads() {
    NSView* host = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 333, 211)];
    host.wantsLayer = YES;
    const int width = 333, height = 211;
    std::string failure;
    auto presenter = detail::createMetalPresenter((__bridge void*)host.layer, width, height, failure);
    if (!presenter) {
        std::cout << "SKIP Metal presenter: " << failure << '\n';
        return false;
    }
    Panel panel;
    ui::Surface surface;
    surface.resize(width, height);
    const detail::PixelRect whole{0, 0, width, height};
    detail::paintRegions(surface, panel, 1, {&whole, 1});
    detail::FrameView frame{surface.pixels(), surface.stride(), width, height};
    need(presenter->present(frame, {&whole, 1}), "Metal full present failed");
    std::vector<std::uint32_t> pixels;
    int w{}, h{};
    need(presenter->readBack(pixels, w, h) && pixels == copyPixels(surface), "the Metal frame texture must match the surface exactly");
    for (double level : {0.9, 0.1}) {
        panel.level = level;
        const auto dirty = detail::devicePixels(panel.meter, 1, width, height);
        detail::paintRegions(surface, panel, 1, {&dirty, 1});
        frame = {surface.pixels(), surface.stride(), width, height};
        need(presenter->present(frame, {&dirty, 1}), "Metal partial present failed");
        need(presenter->readBack(pixels, w, h) && pixels == copyPixels(surface), "a partial Metal upload must leave the texture equal to the surface");
    }
    std::cout << "PASS " << presenter->name() << ": full and partial uploads are pixel exact\n";
    return true;
}

void windowPresents(ui::WindowPresentation mode, bool expectGpu) {
    Panel panel;
    panel.rebuild();
    ui::Window window(panel);
    window.setPresentation(mode);
    need(window.open(0, 300, 200), "window open failed");
    window.show(true);
    for (int i = 0; i < 100 && window.presentationStats().frames == 0; ++i) pump(window);
    const auto first = window.presentationStats();
    need(first.frames > 0, "the window never presented a frame (" + first.backend + ")");
    need(first.gpu == expectGpu, "unexpected presenter: " + first.backend + (first.fallbackReason.empty() ? "" : " (" + first.fallbackReason + ")"));
    panel.level = 0.95;
    panel.invalidateRegion(panel.meter);
    for (int i = 0; i < 100 && window.presentationStats().frames == first.frames; ++i) pump(window);
    const auto after = window.presentationStats();
    need(after.partialFrames >= 1, "a region invalidation must present a partial frame");
    std::cout << "PASS window presenter " << after.backend << ": frames " << after.frames << ", partial " << after.partialFrames
              << ", last " << after.lastPresentedPixels << " px\n";
    window.close();
}

std::string text(id value) {
    if ([value isKindOfClass:NSString.class]) return [value UTF8String];
    return {};
}

void accessibility() {
    Panel panel;
    panel.rebuild();
    ui::Window window(panel);
    need(window.open(0, 300, 200), "window open failed");
    window.show(true);
    pump(window);
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(window.nativeHandle());
    need(view.isAccessibilityElement && [view.accessibilityRole isEqualToString:NSAccessibilityGroupRole], "the editor is not an accessibility group");
    need(text(view.accessibilityLabel) == "Cell macOS Test", "the editor label is the title");
    NSArray* children = view.accessibilityChildren;
    need(children.count == 2, "expected two controls");
    id gain = children[0], bypass = children[1];
    need([[gain accessibilityRole] isEqualToString:NSAccessibilitySliderRole] && text([gain accessibilityLabel]) == "Gain", "slider role and label");
    need([[bypass accessibilityRole] isEqualToString:NSAccessibilityCheckBoxRole] && text([bypass accessibilityLabel]) == "Bypass", "checkbox role and label");
    need([[gain accessibilityValue] doubleValue] == -6 && text([gain accessibilityValueDescription]) == "-6 dB", "slider value and description");
    need([[gain accessibilityMinValue] doubleValue] == -60 && [[gain accessibilityMaxValue] doubleValue] == 12, "slider range");
    need([gain accessibilityParent] == view, "elements belong to the editor view");

    [gain setAccessibilityValue:@(-20)];
    need(panel.gain == -20, "a numeric value reaches the editor");
    [gain setAccessibilityValue:@"-12.5 dB"];
    need(panel.gain == -12.5, "a typed value reaches the editor");
    [gain setAccessibilityValue:@(40)];
    need(panel.gain == -12.5, "an out-of-range value is refused");
    need([gain accessibilityPerformIncrement] && panel.gain == -11.5, "increment reaches the editor");
    need([bypass accessibilityPerformPress] && panel.bypass, "press reaches the editor");
    pump(window);
    need([[bypass accessibilityValue] intValue] == 1, "the checkbox value follows the editor");
    need([view.accessibilityChildren[0] isEqual:gain], "element objects are reused while the layout holds");

    const NSRect frame = [gain accessibilityFrame];
    need(std::abs(frame.size.width - 60) < 0.5 && std::abs(frame.size.height - 60) < 0.5, "control frames are in points");
    const NSPoint centre = NSMakePoint(NSMidX(frame), NSMidY(frame));
    need([view accessibilityHitTest:centre] == gain, "hit testing finds the control under a screen point");
    window.close();
    std::cout << "PASS NSAccessibility: children, roles, labels, values, ranges, setValue, increment, press, frames, hit testing\n";
}
} // namespace

int main() {
    @autoreleasepool {
        try {
            [NSApplication sharedApplication];
            const bool metal = metalPresenterUploads();
            windowPresents(ui::WindowPresentation::software, false);
            windowPresents(ui::WindowPresentation::automatic, metal);
            accessibility();
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << error.what() << '\n';
            return 1;
        }
    }
}
