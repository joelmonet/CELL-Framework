// Original Cell Framework implementation; see LICENSE.
// Accessibility model contracts shared by every native screen-reader bridge.
#include <cell/ui.hpp>
#include "accessibility.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace ui = cell::ui;
namespace detail = cell::ui::detail;
using Role = ui::ControlInfo::Role;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Panel final : ui::Editor {
    std::vector<ui::ControlInfo> list;
    std::uint64_t focus{};
    std::vector<std::pair<std::uint64_t, ui::AccessibleAction>> log;
    double gain = -6;
    void paint(ui::Canvas&, ui::Rect) override {}
    bool pointer(const ui::PointerEvent&) override { return false; }
    std::span<const ui::ControlInfo> controls() const noexcept override { return list; }
    std::uint64_t focusedControl() const noexcept override { return focus; }
    const char* title() const noexcept override { return "Test Panel"; }
    bool accessibleAction(std::uint64_t id, ui::AccessibleAction action, double value) override {
        log.push_back({id, action});
        if (id == 10 && action == ui::AccessibleAction::setValue) { gain = value; return true; }
        if (id == 10 && action == ui::AccessibleAction::increment) { gain += 1; return true; }
        if (action == ui::AccessibleAction::focus) { focus = id; return true; }
        return id == 11;
    }
    void rebuild() {
        list.clear();
        ui::ControlInfo slider;
        slider.id = 1; slider.identity = 10; slider.role = Role::slider; slider.bounds = {10, 10, 40, 40};
        slider.label = "Gain"; slider.valueText = std::to_string(int(gain)) + " dB"; slider.unit = "dB";
        slider.hasValue = true; slider.value = gain; slider.minimum = -60; slider.maximum = 12;
        list.push_back(slider);
        ui::ControlInfo bypass;
        bypass.identity = 11; bypass.role = Role::button; bypass.bounds = {60, 10, 30, 20};
        bypass.accessibleName = "Bypass"; bypass.label = "BYP"; bypass.hasValue = true; bypass.value = 0;
        list.push_back(bypass);
        ui::ControlInfo group;
        group.identity = 12; group.role = Role::group; group.bounds = {0, 0, 200, 100}; group.label = "Main";
        list.push_back(group);
    }
};

void nodes() {
    Panel panel;
    panel.rebuild();
    const auto built = detail::accessibleNodes(panel.list);
    need(built.size() == 3, "every control becomes a node");
    need(built[0].name == "Gain" && built[0].value == "-6 dB" && built[0].hasRange && built[0].minimum == -60, "slider name, value text and range");
    need(built[1].name == "Bypass" && built[1].checkable && !built[1].checked, "accessible names win over labels; buttons with a value are checkable");
    need(!built[2].checkable && !built[2].hasRange, "groups have no value");

    ui::ControlInfo bare;
    bare.role = Role::slider; bare.hasValue = true; bare.value = 0.5; bare.minimum = 0; bare.maximum = 1; bare.unit = "%";
    std::vector<ui::ControlInfo> twins{bare, bare};
    const auto derived = detail::accessibleNodes(twins);
    need(derived[0].identity && derived[1].identity && derived[0].identity != derived[1].identity, "zero identities become unique non-zero identities");
    need(detail::accessibleNodes(twins)[1].identity == derived[1].identity, "derived identities are stable across refreshes");
    need(derived[0].name == "Slider" && derived[0].value == "0.5 %", "fallback name and numeric value text");
    twins[0].identity = twins[1].identity = 77;
    const auto duplicate = detail::accessibleNodes(twins);
    need(duplicate[0].identity == 77 && duplicate[1].identity != 77, "a duplicate identity keeps the first and re-derives the second");
}

void hitTesting() {
    Panel panel;
    panel.rebuild();
    detail::AccessibilityModel model;
    model.refresh(panel, 1);
    const auto snapshot = model.snapshot();
    need(snapshot->hitTest({20, 20})->identity == 10, "controls beat the group that contains them");
    need(snapshot->hitTest({150, 50})->identity == 12, "a group is returned where no control is");
    need(snapshot->hitTest({500, 500}) == nullptr, "outside everything is nothing");
}

void parsing() {
    detail::AccessibleNode node;
    node.unit = "dB"; node.hasRange = true; node.minimum = -60; node.maximum = 12;
    need(detail::parseAccessibleValue(node, " -12.5 dB ") == -12.5, "number with the control's unit");
    need(detail::parseAccessibleValue(node, "+3") == 3, "a leading plus sign");
    need(detail::parseAccessibleValue(node, "\xE2\x88\x92" "6 db") == -6, "a typographic minus and case-insensitive unit");
    need(!detail::parseAccessibleValue(node, "-6 Hz"), "a foreign unit is rejected");
    need(!detail::parseAccessibleValue(node, "20"), "out of range is rejected, not clipped");
    need(!detail::parseAccessibleValue(node, "abc") && !detail::parseAccessibleValue(node, ""), "non-numbers are rejected");
}

void events() {
    Panel panel;
    panel.rebuild();
    detail::AccessibilityModel model;
    auto changes = model.refresh(panel, 2);
    need(changes.size() == 1 && changes[0] == detail::AccessibilityEvent{detail::AccessibilityChange::structure, 0}, "the first refresh reports structure");
    const auto first = model.snapshot();
    need(first->title == "Test Panel" && first->contentScale == 2, "snapshot carries title and scale");
    need(model.refresh(panel, 2).empty() && model.snapshot() == first, "an unchanged editor publishes no new snapshot");

    panel.gain = -3;
    panel.rebuild();
    panel.focus = 10;
    changes = model.refresh(panel, 2);
    const auto has = [&](detail::AccessibilityChange change, std::uint64_t id) {
        for (const auto& event : changes) if (event.change == change && event.identity == id) return true;
        return false;
    };
    need(has(detail::AccessibilityChange::value, 10), "a value change is reported");
    need(has(detail::AccessibilityChange::focus, 10), "a focus change is reported");
    need(!has(detail::AccessibilityChange::structure, 0), "a value change is not a structure change");
    need(model.snapshot()->generation == first->generation, "generation only moves with structure");
    need(model.snapshot()->find(10)->focused, "the focused node is marked");

    panel.list[1].accessibleName = "Bypass all";
    panel.list[1].value = 1;
    panel.list[1].enabled = false;
    panel.list[0].bounds.x = 12;
    changes = model.refresh(panel, 2);
    need(has(detail::AccessibilityChange::name, 11) && has(detail::AccessibilityChange::value, 11), "name and checked-state changes");
    need(has(detail::AccessibilityChange::state, 11) && has(detail::AccessibilityChange::bounds, 10), "enabled and bounds changes");

    panel.list.pop_back();
    changes = model.refresh(panel, 2);
    need(has(detail::AccessibilityChange::structure, 0) && model.snapshot()->generation > first->generation, "removing a control is a structure change");

    panel.focus = 999;  // the editor reports a control it does not list
    model.refresh(panel, 2);
    need(model.snapshot()->focused == 0, "focus on an unlisted control is not exposed");
}

void actions() {
    Panel panel;
    panel.rebuild();
    detail::AccessibilityModel model;
    model.refresh(panel, 1);
    need(model.perform(panel, 10, ui::AccessibleAction::setValue, -20) && panel.gain == -20, "setValue reaches the editor");
    need(!model.perform(panel, 10, ui::AccessibleAction::setValue, 50), "out-of-range values never reach the editor");
    need(!model.perform(panel, 4242, ui::AccessibleAction::activate), "unknown identities are refused");
    panel.list[1].enabled = false;
    model.refresh(panel, 1);
    const auto before = panel.log.size();
    need(!model.perform(panel, 11, ui::AccessibleAction::activate), "disabled controls cannot be activated");
    need(panel.log.size() == before, "a refused action does not reach the editor");
    need(model.perform(panel, 11, ui::AccessibleAction::focus), "disabled controls can still take focus");

    // Requests from another thread are only performed on drain().
    std::thread worker([&] {
        for (int i = 0; i < 3; ++i) model.request(10, ui::AccessibleAction::increment);
        for (int i = 0; i < 100; ++i) model.request(10, ui::AccessibleAction::focus);
    });
    worker.join();
    const auto gain = panel.gain;
    need(panel.gain == gain, "requests do not run until drained");
    need(model.drain(panel), "drain performs queued requests");
    need(panel.gain == gain || panel.gain == gain + 3, "queued increments run on the draining thread");
    need(!model.drain(panel), "the queue is empty after draining");
    std::size_t total = 0;
    for (const auto& entry : panel.log) total += entry.first == 10;
    need(total < 3 + 100 + 10, "the request queue is bounded");
    model.reset();
    need(!model.snapshot() && !model.perform(panel, 10, ui::AccessibleAction::focus), "reset forgets the snapshot");
}
} // namespace

void announcements() {
    Panel panel;
    using P = ui::Editor::Politeness;
    panel.announce("  Preset loaded\n");
    panel.announce("Preset loaded");  // repeat within half a second
    panel.announce("Clipping", P::assertive);
    panel.announce(" \t ");
    auto queued = panel.takeAnnouncements();
    need(queued.size() == 2, "repeats and blank messages are dropped");
    need(queued[0].text == "Preset loaded" && queued[0].politeness == P::polite, "text is trimmed, polite by default");
    need(queued[1].text == "Clipping" && queued[1].politeness == P::assertive, "assertive is kept");
    need(panel.takeAnnouncements().empty(), "taking empties the queue");
    for (int i = 0; i < 12; ++i) panel.announce("Message " + std::to_string(i));
    queued = panel.takeAnnouncements();
    need(queued.size() == 8 && queued.front().text == "Message 4", "the queue keeps the newest eight");
    std::string longText;
    while (longText.size() < 520) longText += "\xe9\x9f\xb3";  // 音, three bytes
    panel.announce(longText);
    queued = panel.takeAnnouncements();
    need(queued.size() == 1 && queued[0].text.size() <= 500 && queued[0].text.size() % 3 == 0, "long text is cut on a character boundary");
}

int main() {
    try {
        nodes();
        hitTesting();
        parsing();
        events();
        actions();
        announcements();
        std::cout << "PASS accessibility model: nodes, identities, hit testing, value parsing, change events, action routing and announcements\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
