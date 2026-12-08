// Original Cell Framework implementation; see LICENSE.
// Widget editors are readable by screen readers with no extra code:
// WidgetHost turns the visible component tree into controls and maps
// accessible actions back onto the widgets.
#include <cell/widgets/controls.hpp>
#include <cell/widgets/navigation.hpp>
#include "accessibility.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace w = cell::ui::widgets;
namespace detail = cell::ui::detail;
using Role = cell::ui::ControlInfo::Role;
using Action = cell::ui::AccessibleAction;

namespace {
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
struct Root : w::Component {
    Root() { setName("Test Plug-in"); }
    void paint(w::Graphics& g) override { g.fillAll(w::Colour{0xff14191a}); }
};
const cell::ui::ControlInfo& find(std::span<const cell::ui::ControlInfo> list, const std::string& name) {
    for (const auto& control : list)
        if (control.accessibleName == name) return control;
    throw std::runtime_error("no control named " + name);
}
bool has(std::span<const cell::ui::ControlInfo> list, const std::string& name) {
    for (const auto& control : list)
        if (control.accessibleName == name) return true;
    return false;
}
} // namespace

int main() {
    try {
        Root root;
        root.setSize(400, 300);
        w::Slider gain;
        gain.setName("Gain");
        gain.setBounds(10, 10, 200, 30);
        gain.setRange(-60, 12, 0.5);
        gain.setTextValueSuffix(" dB");
        gain.setValue(-6, w::dontSendNotification);
        int starts = 0, ends = 0, changes = 0;
        gain.onDragStart = [&] { ++starts; };
        gain.onDragEnd = [&] { ++ends; };
        gain.onValueChange = [&] { ++changes; };
        root.addAndMakeVisible(gain);
        w::ToggleButton bypass("Bypass");
        bypass.setBounds(220, 10, 100, 24);
        root.addAndMakeVisible(bypass);
        w::TextButton reset("Reset");
        reset.setBounds(220, 40, 100, 24);
        int resets = 0;
        reset.onClick = [&] { ++resets; };
        root.addAndMakeVisible(reset);
        w::ToggleButton modeA("Mode A"), modeB("Mode B");
        modeA.setRadioGroupId(7);
        modeB.setRadioGroupId(7);
        modeA.setBounds(10, 50, 80, 24);
        modeB.setBounds(100, 50, 80, 24);
        modeA.setToggleState(true, w::dontSendNotification);
        root.addAndMakeVisible(modeA);
        root.addAndMakeVisible(modeB);
        w::ComboBox character("Character");
        character.addItem("Clean", 1);
        character.addItem("Warm", 2);
        character.addItem("Hot", 3);
        character.setSelectedId(1, w::dontSendNotification);
        character.setBounds(10, 90, 150, 24);
        root.addAndMakeVisible(character);
        w::TextEditor notes("Notes");
        notes.setText("Kick bus", false);
        notes.setBounds(10, 130, 200, 24);
        root.addAndMakeVisible(notes);
        w::Label caption("Caption", "Not interactive");
        caption.setBounds(10, 170, 200, 20);
        root.addAndMakeVisible(caption);
        // A plain container: its children appear in root coordinates.
        w::Component panel;
        panel.setBounds(200, 150, 180, 120);
        root.addAndMakeVisible(panel);
        w::Slider mix;
        mix.getProperties().set("title", w::Value{w::Text{"Dry/Wet"}});
        mix.setName("ignored name");
        mix.setRange(0, 100);
        mix.setBounds(5, 10, 160, 30);
        panel.addAndMakeVisible(mix);
        w::TextButton hidden("Hidden");
        hidden.setBounds(5, 60, 80, 24);
        panel.addChildComponent(hidden);  // not visible
        w::TextButton disabled("Disabled");
        disabled.setBounds(90, 60, 80, 24);
        disabled.setEnabled(false);
        int disabledClicks = 0;
        disabled.onClick = [&] { ++disabledClicks; };
        panel.addAndMakeVisible(disabled);

        w::WidgetHost host(root);
        auto list = host.controls();
        check(std::string(host.title()) == "Test Plug-in", "the root component's name is the editor title");
        check(list.size() == 9, "expected 9 controls, found " + std::to_string(list.size()));
        check(list[0].accessibleName == "Gain" && list.back().accessibleName == "Disabled", "controls follow reading order");
        check(!has(list, "Caption") && !has(list, "Hidden"), "static labels and hidden widgets are not controls");

        const auto& g = find(list, "Gain");
        check(g.role == Role::slider && g.hasValue && g.value == -6 && g.minimum == -60 && g.maximum == 12, "slider value and range");
        check(g.valueText.find("dB") != std::string::npos && g.valueText.find("-6") != std::string::npos, "slider value text: " + g.valueText);
        check(find(list, "Bypass").role == Role::button && find(list, "Bypass").hasValue && find(list, "Bypass").value == 0, "toggles are checkable buttons");
        check(find(list, "Reset").role == Role::button && !find(list, "Reset").hasValue, "plain buttons are not checkable");
        check(find(list, "Mode A").role == Role::choice && find(list, "Mode A").value == 1, "radio groups become selected choices");
        check(find(list, "Character").valueText == "Clean", "a combo box reports its choice");
        check(find(list, "Notes").role == Role::textbox && find(list, "Notes").valueText == "Kick bus", "text editors are text fields");
        const auto& m = find(list, "Dry/Wet");
        check(m.bounds.x == 205 && m.bounds.y == 160 && m.bounds.width == 160, "nested bounds are in editor coordinates");
        check(!find(list, "Disabled").enabled, "disabled widgets are reported disabled");
        const auto gainId = g.identity, bypassId = find(list, "Bypass").identity;
        check(host.controls()[0].identity == gainId, "identities are stable while the widget lives");

        check(host.accessibleAction(gainId, Action::setValue, -20) && gain.getValue() == -20, "setValue moves the slider");
        check(starts == 1 && ends == 1 && changes == 1, "a screen-reader edit is one complete gesture");
        check(host.accessibleAction(gainId, Action::increment, 0) && gain.getValue() == -19.5, "increment uses the slider's interval");
        check(host.accessibleAction(gainId, Action::decrement, 0) && gain.getValue() == -20, "decrement");
        check(host.accessibleAction(bypassId, Action::activate, 0) && bypass.getToggleState(), "activate toggles");
        check(host.controls()[1].value == 1, "the new toggle state is reported");
        check(host.accessibleAction(find(host.controls(), "Reset").identity, Action::activate, 0) && resets == 1, "activate clicks");
        check(host.accessibleAction(find(host.controls(), "Mode B").identity, Action::activate, 0) && modeB.getToggleState(), "activate selects a choice");
        check(host.accessibleAction(find(host.controls(), "Character").identity, Action::increment, 0) && character.getSelectedId() == 2, "increment steps a combo box");
        check(!host.accessibleAction(find(host.controls(), "Disabled").identity, Action::activate, 0) && disabledClicks == 0, "disabled widgets refuse actions");

        check(host.accessibleAction(gainId, Action::focus, 0) && host.focusedControl() == gainId, "focus moves to the widget");
        check(host.focusedControl() == gainId, "focus is reported by identity");

        // The shared model (used by UI Automation, NSAccessibility and AT-SPI).
        detail::AccessibilityModel model;
        model.refresh(host, 1);
        const auto snapshot = model.snapshot();
        check(snapshot->nodes.size() == 9 && snapshot->title == "Test Plug-in" && snapshot->focused == gainId, "widgets reach the accessibility model");
        check(model.perform(host, gainId, Action::setValue, 3) && gain.getValue() == 3, "model actions reach widgets");
        check(!model.perform(host, gainId, Action::setValue, 40), "the model refuses out-of-range values for widgets");

        bypass.setVisible(false);
        const auto events = model.refresh(host, 1);
        bool structure = false;
        for (const auto& event : events) structure = structure || event.change == detail::AccessibilityChange::structure;
        check(structure && model.snapshot()->nodes.size() == 8, "hiding a widget is a structure change");
        check(!host.accessibleAction(bypassId, Action::activate, 0), "hidden widgets refuse actions");

        std::cout << "PASS widget accessibility: roles, names, values, reading order, nesting, gestures, actions, focus and structure changes\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
