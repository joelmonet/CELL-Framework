// Original Cell Framework implementation; see LICENSE.
// Linux: accessibility and appearance settings from the XDG desktop portal
// (org.freedesktop.portal.Settings), which GNOME, KDE and other desktops
// implement. Never starts a service: without a running portal the result is
// the defaults. libdbus is loaded at runtime.
#include "accessibility.hpp"
#include "dbus_runtime.hpp"
#include <functional>
#include <optional>

namespace cell::ui {
namespace {
namespace d = detail::dbus;
constexpr const char* portal = "org.freedesktop.portal.Desktop";
constexpr const char* portalPath = "/org/freedesktop/portal/desktop";
constexpr const char* settingsInterface = "org.freedesktop.portal.Settings";

struct Value { int type{}; std::uint32_t integer{}; double real{}; bool boolean{}; };

// Unwraps nested variants (Read returns v containing v) to a basic value.
std::optional<Value> basic(d::Iter& iter) {
    const auto& a = d::api();
    for (int depth = 0; depth < 4 && a.iterGetArgType(&iter) == d::typeVariant; ++depth) {
        d::Iter inner{};
        a.iterRecurse(&iter, &inner);
        iter = inner;
    }
    Value value;
    value.type = a.iterGetArgType(&iter);
    switch (value.type) {
    case d::typeUint32: case d::typeInt32: a.iterGetBasic(&iter, &value.integer); return value;
    case d::typeBoolean: { std::uint32_t b{}; a.iterGetBasic(&iter, &b); value.boolean = b; return value; }
    case d::typeDouble: a.iterGetBasic(&iter, &value.real); return value;
    default: return std::nullopt;
    }
}

class Portal {
public:
    Portal() {
        const auto& a = d::api();
        if (!a.loaded) return;
        d::Error error{};
        a.errorInit(&error);
        connection_ = a.busGetPrivate(0 /* session */, &error);
        if (!connection_) { a.errorFree(&error); return; }
        a.setExitOnDisconnect(connection_, 0);
    }
    ~Portal() {
        if (!connection_) return;
        d::api().connectionClose(connection_);
        d::api().connectionUnref(connection_);
    }
    bool available() {
        if (!connection_) return false;
        bool owned = false;
        call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
             [](d::Writer& w) { w.string(portal); }, [&](d::Message* reply) {
                 d::Iter iter{};
                 std::uint32_t value{};
                 if (d::api().iterInit(reply, &iter) && d::api().iterGetArgType(&iter) == d::typeBoolean) d::api().iterGetBasic(&iter, &value);
                 owned = value;
             });
        return owned;
    }
    std::optional<Value> read(const char* space, const char* key) {
        std::optional<Value> result;
        const auto parse = [&](d::Message* reply) {
            d::Iter iter{};
            if (d::api().iterInit(reply, &iter)) result = basic(iter);
        };
        // ReadOne (portal version 2) returns v; the older Read returns v(v).
        if (!call(portal, portalPath, settingsInterface, "ReadOne", [&](d::Writer& w) { w.string(space).string(key); }, parse))
            call(portal, portalPath, settingsInterface, "Read", [&](d::Writer& w) { w.string(space).string(key); }, parse);
        return result;
    }
private:
    bool call(const char* destination, const char* path, const char* interface, const char* member,
              const std::function<void(d::Writer&)>& args, const std::function<void(d::Message*)>& handle) {
        const auto& a = d::api();
        auto* request = a.newMethodCall(destination, path, interface, member);
        if (!request) return false;
        { d::Writer w(request); args(w); }
        d::Error error{};
        a.errorInit(&error);
        // Short: the GUI thread waits for this.
        auto* reply = a.sendWithReplyAndBlock(connection_, request, 250, &error);
        a.messageUnref(request);
        if (!reply) { a.errorFree(&error); return false; }
        handle(reply);
        a.messageUnref(reply);
        return true;
    }
    d::Connection* connection_{};
};
} // namespace

SystemAccessibility systemAccessibility() {
    SystemAccessibility settings;
    if (detail::systemAccessibilityOverride(settings)) return settings;
    static Portal portal;  // GUI thread only
    if (!portal.available()) return settings;
    if (const auto v = portal.read("org.freedesktop.appearance", "color-scheme")) settings.darkMode = v->integer == 1;
    if (const auto v = portal.read("org.freedesktop.appearance", "contrast")) settings.highContrast = v->integer == 1;
    if (const auto v = portal.read("org.freedesktop.appearance", "reduced-motion")) settings.reduceMotion = v->integer == 1;
    // GNOME settings the portal also exposes.
    if (const auto v = portal.read("org.gnome.desktop.a11y.interface", "high-contrast"); v && v->type == d::typeBoolean)
        settings.highContrast = settings.highContrast || v->boolean;
    if (const auto v = portal.read("org.gnome.desktop.interface", "enable-animations"); v && v->type == d::typeBoolean)
        settings.reduceMotion = settings.reduceMotion || !v->boolean;
    if (const auto v = portal.read("org.gnome.desktop.interface", "text-scaling-factor"); v && v->type == d::typeDouble && v->real >= 0.5 && v->real <= 4)
        settings.textScale = v->real;
    return settings;
}

} // namespace cell::ui
