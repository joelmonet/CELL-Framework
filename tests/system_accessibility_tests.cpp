// Original Cell Framework implementation; see LICENSE.
// Operating-system accessibility settings: the override, the theme
// adaptation, change notification, widget broadcast and, on Linux, the
// desktop-portal reader against a fake portal on a private session bus.
#include <cell/ui.hpp>
#include <cell/ui_accessibility_audit.hpp>
#include <cell/ui_theme.hpp>
#include <cell/widgets/component.hpp>
#include "accessibility.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#if defined(__linux__)
#include "dbus_runtime.hpp"
#include <unistd.h>
#include <atomic>
#include <cstring>
#include <thread>
#endif

namespace ui = cell::ui;
namespace themes = cell::ui::themes;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
void setOverride(const char* value) {
#if defined(_WIN32)
    _putenv_s("CELL_SYSTEM_ACCESSIBILITY", value ? value : "");
    if (!value) _putenv("CELL_SYSTEM_ACCESSIBILITY=");
#else
    if (value) ::setenv("CELL_SYSTEM_ACCESSIBILITY", value, 1);
    else ::unsetenv("CELL_SYSTEM_ACCESSIBILITY");
#endif
}

bool sameColors(const themes::Theme& a, const themes::Theme& b) {
    for (std::size_t i = 0; i < a.colors.size(); ++i)
        if (a.colors[i].argb != b.colors[i].argb) return false;
    return true;
}

void overrides() {
    setOverride("high-contrast, reduce-motion,dark,text-scale=1.25,unknown");
    auto s = ui::systemAccessibility();
    need(s.highContrast && s.reduceMotion && s.darkMode && !s.reduceTransparency, "flags parse");
    need(s.textScale == 1.25, "text scale parses");
    setOverride("text-scale=9,reduce-transparency");
    s = ui::systemAccessibility();
    need(s.textScale == 1 && s.reduceTransparency && !s.highContrast, "out-of-range text scale is ignored");
    setOverride("");
    need(ui::systemAccessibility() == ui::SystemAccessibility{}, "an empty override means all off");
    std::cout << "PASS override: CELL_SYSTEM_ACCESSIBILITY replaces the system values\n";
}

void themeAdaptation() {
    themes::Theme theme;  // the stock theme: muted text and edges are below target
    need(!ui::auditThemeContrast(theme).issues.empty(), "the stock theme starts with contrast findings");
    ui::SystemAccessibility settings;
    need(themes::adaptToSystem(theme, settings) == theme, "default settings change nothing");

    settings.highContrast = true;
    const auto strong = themes::adaptToSystem(theme, settings);
    const auto audit = ui::auditThemeContrast(strong);
    need(audit.issues.empty(), "high contrast clears every contrast finding:\n" + audit.text());
    for (auto role : {themes::Role::background, themes::Role::panel, themes::Role::surface}) {
        need(themes::contrast(strong.color(themes::Role::ink), strong.color(role)) >= 7 - 1e-9, "text reaches 7:1");
        need(strong.color(role).argb == theme.color(role).argb, "surfaces are kept");
    }
    need(strong.glow == 0 && strong.texture == 0, "high contrast removes glow and texture");
    strong.validate();
    need(themes::adaptToSystem(strong, settings) == strong, "adapting twice is stable");

    // A light theme moves the other way.
    auto light = theme;
    light.colors[unsigned(themes::Role::background)] = ui::Color(0xfff4f4f0);
    light.colors[unsigned(themes::Role::panel)] = ui::Color(0xffe8e8e2);
    light.colors[unsigned(themes::Role::surface)] = ui::Color(0xffffffff);
    light.colors[unsigned(themes::Role::ink)] = ui::Color(0xff707070);
    light.colors[unsigned(themes::Role::muted)] = ui::Color(0xffb0b0b0);
    const auto lightStrong = themes::adaptToSystem(light, settings);
    need(themes::relativeLuminance(lightStrong.color(themes::Role::ink)) < themes::relativeLuminance(light.color(themes::Role::ink)),
         "on a light theme text darkens");
    need(themes::contrast(lightStrong.color(themes::Role::muted), light.color(themes::Role::panel)) >= 4.5 - 1e-9, "light secondary text reaches 4.5:1");

    ui::SystemAccessibility calm;
    calm.reduceTransparency = true;
    calm.textScale = 1.25;
    const auto quiet = themes::adaptToSystem(theme, calm);
    need(quiet.glow == 0 && quiet.texture == 0 && sameColors(quiet, theme), "reduce transparency removes glow only");
    need(quiet.fontScale == 1.25, "text scale multiplies fontScale");
    calm.textScale = 2.25;
    need(themes::adaptToSystem(theme, calm).fontScale == 1.5, "text scale stays inside the valid theme range");
    std::cout << "PASS themes: high contrast reaches WCAG AA/AAA on dark and light themes; transparency and text size\n";
}

struct Recorder final : ui::Editor {
    int changes{}, repaints{};
    void paint(ui::Canvas&, ui::Rect) override {}
    bool pointer(const ui::PointerEvent&) override { return false; }
    void systemAccessibilityChanged(const ui::SystemAccessibility& settings) override {
        ++changes;
        Editor::systemAccessibilityChanged(settings);
    }
};

void watch() {
    Recorder editor;
    editor.invalidate = [&] { ++editor.repaints; };
    ui::detail::SystemAccessibilityWatch watch;
    setOverride("");
    watch.refresh(editor);
    watch.refresh(editor);
    need(editor.changes == 1 && editor.repaints == 1, "the first read always notifies, repeats do not");
    setOverride("reduce-motion");
    watch.refresh(editor);
    need(editor.changes == 2 && editor.accessibilitySettings.reduceMotion, "a change notifies and is stored");
    watch.forget();
    watch.refresh(editor);
    need(editor.changes == 3, "forget makes the next read notify (a reopened window)");
    std::cout << "PASS change notification: editors hear about changes once\n";
}

struct Knob final : cell::ui::widgets::Component {
    int heard{};
    bool motion = true;
    void systemAccessibilityChanged(const ui::SystemAccessibility& s) override { ++heard; motion = !s.reduceMotion; }
};
struct Panel final : cell::ui::widgets::Component {
    Knob a, b;
    int heard{};
    Panel() { addAndMakeVisible(a); addAndMakeVisible(b); setSize(200, 100); }
    void systemAccessibilityChanged(const ui::SystemAccessibility&) override {
        ++heard;
        removeChildComponent(&b);  // handlers may change the tree
    }
};

void widgets() {
    Panel panel;
    cell::ui::widgets::WidgetHost host(panel);
    int repaints = 0;
    host.invalidate = [&] { ++repaints; };
    ui::SystemAccessibility settings;
    settings.reduceMotion = true;
    host.systemAccessibilityChanged(settings);
    need(panel.heard == 1 && panel.a.heard == 1 && !panel.a.motion, "parents and children hear the change");
    need(panel.b.heard == 0, "a component removed by a parent's handler is skipped");
    need(host.accessibilitySettings.reduceMotion && repaints >= 1, "the host stores the settings and repaints");
    std::cout << "PASS widgets: settings reach every component in the tree\n";
}

#if defined(__linux__)
namespace d = ui::detail::dbus;
// A minimal org.freedesktop.portal.Settings on the private session bus.
// Answers ReadOne for appearance keys; GNOME keys use the old Read form so
// both reply shapes are exercised.
struct FakePortal {
    std::atomic<bool> stop{}, ready{};
    std::thread thread;
    static d::Handled message(d::Connection* connection, d::Message* request, void*) {
        const auto& a = d::api();
        const char* member = a.messageGetMember(request);
        d::Reader in(request);
        const auto space = in.string(), key = in.string();
        d::Message* reply = nullptr;
        const bool readOne = member && std::strcmp(member, "ReadOne") == 0;
        const bool read = member && std::strcmp(member, "Read") == 0;
        const auto answer = [&](const char* signature, auto write) {
            reply = a.newMethodReturn(request);
            d::Writer w(reply);
            if (read) w.open(d::typeVariant, "v");
            w.open(d::typeVariant, signature);
            write(w);
            w.close();
            if (read) w.close();
        };
        if (readOne && space == "org.freedesktop.appearance") {
            if (key == "color-scheme") answer("u", [](d::Writer& w) { w.uint32(1); });
            else if (key == "contrast") answer("u", [](d::Writer& w) { w.uint32(0); });
            // reduced-motion is not offered: older portals.
        } else if (read && space == "org.gnome.desktop.a11y.interface" && key == "high-contrast") {
            answer("b", [](d::Writer& w) { w.boolean(true); });
        } else if (read && space == "org.gnome.desktop.interface" && key == "enable-animations") {
            answer("b", [](d::Writer& w) { w.boolean(false); });
        } else if (read && space == "org.gnome.desktop.interface" && key == "text-scaling-factor") {
            answer("d", [](d::Writer& w) { w.real(1.5); });
        }
        if (!reply) reply = a.newError(request, "org.freedesktop.portal.Error.NotFound", "Requested setting not found");
        a.connectionSend(connection, reply, nullptr);
        a.messageUnref(reply);
        return d::Handled::yes;
    }
    void start() {
        thread = std::thread([this] {
            const auto& a = d::api();
            d::Error error{};
            a.errorInit(&error);
            auto* connection = a.busGetPrivate(0, &error);
            if (!connection) { a.errorFree(&error); ready = true; return; }
            a.setExitOnDisconnect(connection, 0);
            auto* request = a.newMethodCall("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName");
            { d::Writer w(request); w.string("org.freedesktop.portal.Desktop").uint32(4); }
            if (auto* reply = a.sendWithReplyAndBlock(connection, request, 2000, &error)) a.messageUnref(reply);
            else a.errorFree(&error);
            a.messageUnref(request);
            static const d::ObjectVTable table{nullptr, &FakePortal::message, nullptr, nullptr, nullptr, nullptr};
            a.tryRegisterFallback(connection, "/org/freedesktop/portal/desktop", &table, this, nullptr);
            ready = true;
            while (!stop) {
                a.readWrite(connection, 20);
                while (a.dispatch(connection) == 0) {}
            }
            a.connectionClose(connection);
            a.connectionUnref(connection);
        });
        while (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ~FakePortal() { stop = true; if (thread.joinable()) thread.join(); }
};

void portal() {
    if (!d::api().loaded) { std::cout << "SKIP portal: libdbus is not available\n"; return; }
    setOverride(nullptr);
    need(ui::systemAccessibility() == ui::SystemAccessibility{}, "without a portal the defaults are returned");
    FakePortal fake;
    fake.start();
    const auto s = ui::systemAccessibility();
    need(s.darkMode, "color-scheme 1 is dark (ReadOne)");
    need(s.highContrast, "GNOME high-contrast (Read, nested variant)");
    need(s.reduceMotion, "GNOME enable-animations false is reduced motion");
    need(s.textScale == 1.5, "GNOME text-scaling-factor");
    need(!s.reduceTransparency, "the portal has no transparency setting");
    std::cout << "PASS Linux portal: appearance and GNOME accessibility keys over D-Bus\n";
}
#endif
} // namespace

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    try {
#if defined(__linux__)
        // The portal test needs a private session bus; never use the real one.
        if (!std::getenv("CELL_SYSTEM_ACCESSIBILITY_TEST_BUS") && access("/usr/bin/dbus-run-session", X_OK) == 0) {
            ::setenv("CELL_SYSTEM_ACCESSIBILITY_TEST_BUS", "1", 1);
            execl("/usr/bin/dbus-run-session", "dbus-run-session", "--", argv[0], nullptr);
        }
        const bool privateBus = std::getenv("CELL_SYSTEM_ACCESSIBILITY_TEST_BUS") != nullptr;
        if (!privateBus) ::unsetenv("DBUS_SESSION_BUS_ADDRESS");
#endif
        overrides();
        themeAdaptation();
        watch();
        widgets();
#if defined(__linux__)
        if (privateBus) portal();
        else std::cout << "SKIP portal: dbus-run-session is not installed\n";
#endif
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
