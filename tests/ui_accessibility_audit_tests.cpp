// Original Cell Framework implementation; see LICENSE.
// The accessibility audit finds what would block screen-reader and keyboard
// users, stays quiet for a well-built editor, and runs on the SDK's own UIs.
#include <cell/ui_accessibility_audit.hpp>
#include <cell/widgets/controls.hpp>
#include "theme_editor_integration.hpp"
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace ui = cell::ui;
namespace w = cell::ui::widgets;
using Role = ui::ControlInfo::Role;

namespace {
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
bool has(const ui::AccessibilityAudit& audit, const std::string& rule, const std::string& control = {}) {
    for (const auto& issue : audit.issues)
        if (issue.rule == rule && (control.empty() || issue.control == control)) return true;
    return false;
}

// Every mistake the audit should catch, in one editor.
struct Careless final : ui::Editor {
    std::vector<ui::ControlInfo> list;
    Careless() {
        ui::ControlInfo unnamed; unnamed.identity = 1; unnamed.role = Role::slider; unnamed.bounds = {10, 10, 60, 60};
        unnamed.hasValue = true; unnamed.value = 0.5; unnamed.minimum = 0; unnamed.maximum = 1; unnamed.valueText = "50 %";
        ui::ControlInfo tiny; tiny.identity = 2; tiny.role = Role::button; tiny.bounds = {80, 10, 12, 12}; tiny.label = "Solo";
        ui::ControlInfo bare; bare.identity = 3; bare.role = Role::slider; bare.bounds = {10, 80, 60, 60}; bare.label = "Drive";
        bare.hasValue = true; bare.value = 2; bare.minimum = 0; bare.maximum = 10;
        ui::ControlInfo twin = tiny; twin.bounds = {100, 10, 40, 40}; twin.label = "Mute";  // same identity as "Solo"
        ui::ControlInfo outside; outside.identity = 5; outside.role = Role::button; outside.bounds = {280, 180, 60, 40}; outside.label = "Help";
        ui::ControlInfo broken; broken.identity = 6; broken.role = Role::slider; broken.bounds = {10, 150, 60, 30}; broken.label = "Mix";
        broken.hasValue = true; broken.value = 3; broken.minimum = 1; broken.maximum = 1; broken.valueText = "3";
        ui::ControlInfo again; again.identity = 7; again.role = Role::button; again.bounds = {150, 60, 40, 40}; again.label = "Help";
        list = {unnamed, tiny, bare, twin, outside, broken, again};
    }
    void paint(ui::Canvas& c, ui::Rect b) override { c.fill(b, ui::Color{0xff101010}); }
    bool pointer(const ui::PointerEvent&) override { return false; }
    ui::Point preferredSize() const noexcept override { return {300, 200}; }
    std::span<const ui::ControlInfo> controls() const noexcept override { return list; }
    std::uint64_t focusedControl() const noexcept override { return 99; }  // stale
};

struct Root : w::Component {
    Root() { setName("Tidy"); }
    void paint(w::Graphics& g) override { g.fillAll(w::Colour{0xff14191a}); }
};
} // namespace

int main() {
    try {
        // Contrast arithmetic (WCAG reference values).
        check(std::abs(ui::contrastRatio(ui::Color{0xff000000}, ui::Color{0xffffffff}) - 21) < 1e-9, "black on white is 21:1");
        check(std::abs(ui::contrastRatio(ui::Color{0xff777777}, ui::Color{0xffffffff}) - 4.48) < 0.01, "#777 on white is 4.48:1");

        Careless careless;
        auto audit = ui::auditAccessibility(careless);
        check(!audit.passed(), "a careless editor fails");
        for (const char* rule : {"name", "target-size", "value-text", "identity", "bounds", "range", "focus", "keyboard", "duplicate-name"})
            check(has(audit, rule), std::string("missing rule ") + rule + ":\n" + audit.text());
        check(has(audit, "target-size", "Solo") && has(audit, "value-text", "Drive") && has(audit, "duplicate-name", "Help"), "issues name their control:\n" + audit.text());
        check(audit.json().find("\"rule\": \"target-size\"") != std::string::npos, "JSON report");
        check(audit.issues.front().severity == ui::AccessibilityIssue::Severity::error, "errors are listed first");

        // A widget editor built normally passes without accessibility code.
        Root root;
        root.setSize(320, 200);
        w::Slider gain; gain.setName("Gain"); gain.setBounds(20, 20, 200, 30); gain.setRange(-60, 12); gain.setTextValueSuffix(" dB");
        w::TextButton reset("Reset"); reset.setBounds(20, 70, 100, 28);
        w::ToggleButton bypass("Bypass"); bypass.setBounds(140, 70, 100, 28);
        for (w::Component* c : {static_cast<w::Component*>(&gain), static_cast<w::Component*>(&reset), static_cast<w::Component*>(&bypass)}) root.addAndMakeVisible(*c);
        w::WidgetHost host(root);
        audit = ui::auditAccessibility(host, {320, 200});
        check(audit.controls == 3 && audit.passed(), "a tidy widget editor passes:\n" + audit.text());
        check(!has(audit, "keyboard"), "Tab reaches every widget:\n" + audit.text());

        // The SDK's own theme editor, as shipped in the example.
        const auto folder = std::filesystem::temp_directory_path() / "cell-a11y-audit-themes";
        std::filesystem::remove_all(folder);
        cell::examples::ThemeExampleEditor themes(folder.string());
        themes.openThemeEditor();
        audit = ui::auditAccessibility(themes);
        std::cout << "Theme editor example:\n" << audit.text();
        check(audit.controls > 10, "the theme editor exposes its controls");
        check(audit.passed() && !has(audit, "name") && !has(audit, "identity") && !has(audit, "bounds") && !has(audit, "focus") &&
              !has(audit, "value-text") && !has(audit, "duplicate-name"),
              "the theme editor has names, identities, bounds, focus, value text and distinct names right:\n" + audit.text());

        // Theme contrast: the SDK default and the example's stock themes.
        const auto defaults = ui::auditThemeContrast(ui::themes::Theme{});
        std::cout << "Default theme:\n" << defaults.text();
        // Primary text passes everywhere. Known findings (left for a design
        // decision): muted on surface and edge outlines fall short.
        for (const auto& issue : defaults.issues) check(issue.message.rfind("ink on", 0) != 0, "primary text contrast:\n" + defaults.text());
        for (const auto& stock : cell::examples::exampleThemes()) std::cout << "Stock theme " << stock.name << ":\n" << ui::auditThemeContrast(stock).text();
        ui::themes::Theme dim;
        dim.name = "Dim";
        dim.colors[unsigned(ui::themes::Role::ink)] = ui::Color{0xff4a5a5f};
        const auto low = ui::auditThemeContrast(dim);
        check(!low.passed() && has(low, "text-contrast", "Dim"), "low-contrast text is an error:\n" + low.text());

        std::filesystem::remove_all(folder);
        std::cout << "PASS accessibility audit: rules, severities, widget editors, the SDK theme editor and theme contrast\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
