// SPDX-License-Identifier: Apache-2.0
#include "gain.hpp"

#include <cell/ui.hpp>

#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cell;
using namespace cell::ui;

void require(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

ControlInfo findControl(const Editor& editor, std::string_view title) {
    for (const auto& control : editor.controls())
        if (control.accessibleName.starts_with(title)) return control;
    throw std::runtime_error("Missing native control " + std::string(title));
}
}

int main() {
    try {
        using namespace cell;
        using namespace cell::ui;
        Engine engine(plugin::descriptor(), plugin::createProcessor());
        auto editor = plugin::createEditor(engine);
        editor->visibility(true);
        const auto size = editor->preferredSize();
        require(size.x > 0 && size.y > 0, "Native editor has an invalid size");
        const Rect bounds{0, 0, size.x, size.y};
        Surface surface;
        surface.resize(int(size.x), int(size.y));
        const auto draw = [&] {
            editor->advanceFrame();
            surface.render([&](Canvas& canvas) { editor->paint(canvas, bounds); });
        };
        draw();

        const auto hdr = findControl(*editor, "HDR theme");
        const auto modern = findControl(*editor, "MODERN theme");
        const auto trim = findControl(*editor, "Trim");
        const auto patch = findControl(*editor, "C5 ");
        require(editor->accessibleAction(patch.identity, AccessibleAction::activate),
                "Could not recall a patch from the native grid");
        require(engine.parameters().getAcquire(example::gainId) == -28, "Native patch recalled the wrong trim");
        ParameterEdit edit;
        while (engine.pollEdit(edit)) {}

        require(editor->accessibleAction(trim.identity, AccessibleAction::focus), "Could not focus the trim");
        draw();
        const auto focus = editor->focusedControl();
        require(focus == trim.identity, "Trim did not acquire keyboard focus");
        const auto state = engine.saveState();
        const auto bytes = std::size_t(surface.stride()) * surface.height();
        std::vector<std::byte> before(bytes);
        std::memcpy(before.data(), surface.pixels(), bytes);

        require(editor->accessibleAction(modern.identity, AccessibleAction::activate), "Could not switch to MODERN");
        draw();
        const auto switched = findControl(*editor, "Trim");
        require(std::memcmp(before.data(), surface.pixels(), bytes) != 0, "Theme switch did not change native pixels");
        require(switched.identity == trim.identity && switched.bounds.x == trim.bounds.x &&
                switched.bounds.y == trim.bounds.y && switched.bounds.width == trim.bounds.width &&
                switched.bounds.height == trim.bounds.height && editor->focusedControl() == focus,
                "Theme switch changed trim identity, placement, or focus");
        require(findControl(*editor, "C5 ").value == 1, "The active patch indication changed");
        require(engine.saveState() == state && !engine.pollEdit(edit),
                "Theme switching changed saved processor state or sent an automation edit");
        require(editor->accessibleAction(hdr.identity, AccessibleAction::activate), "Could not switch back to HDR");
        draw();
        require(std::memcmp(before.data(), surface.pixels(), bytes) == 0,
                "Switching back did not restore the original native appearance");

        require(editor->accessibleAction(trim.identity, AccessibleAction::setValue, -17),
                "Trim could not be edited after switching themes");
        require(engine.parameters().getAcquire(example::gainId) == -17, "Trim lost its parameter binding");
        require(engine.loadState(state), "Could not restore the saved banked state");
        draw();
        require(findControl(*editor, "Trim").value == -28, "The native editor did not follow session recall");
        std::cout << "PASS native banked grid, live themes, focus, automation and state recall\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
