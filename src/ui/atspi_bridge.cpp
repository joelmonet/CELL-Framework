// Original Cell Framework implementation; see LICENSE.
// Implements the AT-SPI 2 D-Bus interfaces (Accessible, Application,
// Component, Action, Value and Properties) for a Cell editor, from the
// published interface definitions. Requests are dispatched on the GUI thread
// from Window::poll(), so they may use the editor and Xlib directly.
#include "atspi_bridge.hpp"
#include "accessibility.hpp"
#include "dbus_runtime.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace cell::ui::detail {
namespace {
namespace d = dbus;

constexpr const char* prefix = "/org/a11y/atspi/accessible";
constexpr const char* rootPath = "/org/a11y/atspi/accessible/root";
constexpr const char* framePath = "/org/a11y/atspi/accessible/editor";
constexpr const char* nullPath = "/org/a11y/atspi/null";
constexpr const char* iAccessible = "org.a11y.atspi.Accessible";
constexpr const char* iApplication = "org.a11y.atspi.Application";
constexpr const char* iComponent = "org.a11y.atspi.Component";
constexpr const char* iAction = "org.a11y.atspi.Action";
constexpr const char* iValue = "org.a11y.atspi.Value";
constexpr const char* iProperties = "org.freedesktop.DBus.Properties";
constexpr const char* iIntrospectable = "org.freedesktop.DBus.Introspectable";

// AtspiRole and AtspiStateType values from the AT-SPI specification.
enum Role : std::uint32_t { roleCheckBox = 7, roleFrame = 23, roleButton = 43, roleRadioButton = 44, roleSlider = 51,
                            roleToggleButton = 62, roleApplication = 75, roleEntry = 79, roleGrouping = 99 };
enum StateBit : unsigned { stateActive = 1, stateChecked = 4, stateEditable = 7, stateEnabled = 8, stateFocusable = 11, stateFocused = 12,
                        stateSensitive = 24, stateShowing = 25, stateSingleLine = 26, stateVisible = 30, stateCheckable = 41 };
constexpr std::uint32_t coordScreen = 0, coordWindow = 1;

std::string controlPath(std::uint64_t identity) {
    char text[64];
    std::snprintf(text, sizeof text, "%s/c%016llx", prefix, static_cast<unsigned long long>(identity));
    return text;
}
std::optional<std::uint64_t> identityOf(std::string_view path) {
    const std::string start = std::string(prefix) + "/c";
    if (!path.starts_with(start) || path.size() != start.size() + 16) return std::nullopt;
    std::uint64_t value{};
    for (char c : path.substr(start.size())) {
        value <<= 4;
        if (c >= '0' && c <= '9') value |= std::uint64_t(c - '0');
        else if (c >= 'a' && c <= 'f') value |= std::uint64_t(c - 'a' + 10);
        else return std::nullopt;
    }
    return value;
}

Role roleOf(const AccessibleNode& node) {
    switch (node.role) {
    case ControlInfo::Role::slider: return roleSlider;
    case ControlInfo::Role::textbox: return roleEntry;
    case ControlInfo::Role::button: return node.checkable ? roleToggleButton : roleButton;
    case ControlInfo::Role::choice: return roleRadioButton;
    case ControlInfo::Role::group: return roleGrouping;
    }
    return roleGrouping;
}
const char* roleName(std::uint32_t role) {
    switch (role) {
    case roleApplication: return "application";
    case roleFrame: return "frame";
    case roleSlider: return "slider";
    case roleEntry: return "entry";
    case roleButton: return "push button";
    case roleToggleButton: return "toggle button";
    case roleRadioButton: return "radio button";
    case roleCheckBox: return "check box";
    default: return "grouping";
    }
}
} // namespace

struct AtspiBridge::State {
    Display* display{};
    ::Window window{};
    d::Connection* connection{};
    std::string bus;
    std::string registryBus;     // desktop reference returned by Embed
    std::string registryPath = nullPath;
    bool registered{};
    std::int32_t applicationId{};
    AccessibilityModel model;
    Editor* editor{};            // valid only while poll() dispatches
    double scale = 1;
    bool focused{}, wasFocused{};

    ~State() {
        if (!connection) return;
        d::api().unregisterObjectPath(connection, prefix);
        d::api().connectionClose(connection);
        d::api().connectionUnref(connection);
    }

    std::shared_ptr<const AccessibleSnapshot> snapshot() const { return model.snapshot(); }

    // Editor origin in screen pixels and relative to its top-level window.
    struct Origin { int screenX{}, screenY{}, windowX{}, windowY{}; };
    Origin origin() const {
        Origin o;
        ::Window child{};
        const ::Window root = DefaultRootWindow(display);
        XTranslateCoordinates(display, window, root, 0, 0, &o.screenX, &o.screenY, &child);
        // The top-level is the ancestor whose parent is the root window.
        ::Window at = window, top = window;
        for (int depth = 0; depth < 64; ++depth) {
            ::Window rootReturn{}, parent{}, *children{};
            unsigned count{};
            if (!XQueryTree(display, at, &rootReturn, &parent, &children, &count)) break;
            if (children) XFree(children);
            if (!parent || parent == rootReturn) { top = at; break; }
            at = parent;
        }
        int topX{}, topY{};
        XTranslateCoordinates(display, top, root, 0, 0, &topX, &topY, &child);
        o.windowX = o.screenX - topX;
        o.windowY = o.screenY - topY;
        return o;
    }
    struct Box { int x, y, width, height; };
    Box extents(Rect logical, std::uint32_t coordinates) const {
        const auto o = origin();
        const int baseX = coordinates == coordScreen ? o.screenX : coordinates == coordWindow ? o.windowX : 0;
        const int baseY = coordinates == coordScreen ? o.screenY : coordinates == coordWindow ? o.windowY : 0;
        return {baseX + int(std::lround(logical.x * scale)), baseY + int(std::lround(logical.y * scale)),
                int(std::lround(logical.width * scale)), int(std::lround(logical.height * scale))};
    }
    Rect frameBounds() const {
        XWindowAttributes attributes{};
        if (!XGetWindowAttributes(display, window, &attributes)) return {};
        return {0, 0, attributes.width / scale, attributes.height / scale};
    }

    void reply(d::Message* message, const std::function<void(d::Writer&)>& fill) {
        if (d::api().messageGetNoReply(message)) return;
        auto* out = d::api().newMethodReturn(message);
        if (!out) return;
        if (fill) { d::Writer writer(out); fill(writer); }
        d::api().connectionSend(connection, out, nullptr);
        d::api().messageUnref(out);
    }
    void error(d::Message* message, const char* name, const char* text) {
        if (d::api().messageGetNoReply(message)) return;
        auto* out = d::api().newError(message, name, text);
        if (!out) return;
        d::api().connectionSend(connection, out, nullptr);
        d::api().messageUnref(out);
    }

    // What every object path refers to.
    enum class Kind { root, frame, control, none };
    struct Target { Kind kind = Kind::none; AccessibleNode node; std::size_t index{}; };
    Target resolve(std::string_view path) const {
        if (path == rootPath) return {Kind::root, {}, 0};
        if (path == framePath) return {Kind::frame, {}, 0};
        const auto id = identityOf(path);
        const auto current = snapshot();
        if (!id || !current) return {};
        const auto index = current->indexOf(*id);
        if (index < 0) return {};
        return {Kind::control, current->nodes[std::size_t(index)], std::size_t(index)};
    }

    std::uint32_t role(const Target& t) const {
        return t.kind == Kind::root ? roleApplication : t.kind == Kind::frame ? roleFrame : roleOf(t.node);
    }
    std::string name(const Target& t) const {
        if (t.kind == Kind::control) return t.node.name;
        const auto current = snapshot();
        return current ? current->title : std::string();
    }
    std::int32_t childCount(const Target& t) const {
        if (t.kind == Kind::root) return 1;
        if (t.kind == Kind::frame) { const auto current = snapshot(); return current ? std::int32_t(current->nodes.size()) : 0; }
        return 0;
    }
    void parent(d::Writer& w, const Target& t) const {
        if (t.kind == Kind::root) w.reference(registryBus, registryPath);
        else if (t.kind == Kind::frame) w.reference(bus, rootPath);
        else w.reference(bus, framePath);
    }
    bool hasAction(const Target& t) const {
        return t.kind == Kind::control && (t.node.role == ControlInfo::Role::button || t.node.role == ControlInfo::Role::choice);
    }
    bool hasValue(const Target& t) const { return t.kind == Kind::control && t.node.hasRange; }
    std::array<std::uint32_t, 2> states(const Target& t) const {
        std::array<std::uint32_t, 2> bits{};
        const auto set = [&](unsigned s) { bits[s / 32] |= 1u << (s % 32); };
        if (t.kind == Kind::root) return bits;
        set(stateVisible); set(stateShowing);
        if (t.kind == Kind::frame) {
            set(stateEnabled); set(stateSensitive);
            if (focused) set(stateActive);
            return bits;
        }
        if (t.node.enabled) { set(stateEnabled); set(stateSensitive); }
        if (t.node.role != ControlInfo::Role::group) set(stateFocusable);
        if (t.node.focused && focused) set(stateFocused);
        if (t.node.checkable) { set(stateCheckable); if (t.node.checked) set(stateChecked); }
        if (t.node.role == ControlInfo::Role::textbox) { set(stateSingleLine); if (t.node.enabled) set(stateEditable); }
        return bits;
    }
    std::vector<const char*> interfaces(const Target& t) const {
        std::vector<const char*> list{iAccessible};
        if (t.kind == Kind::root) { list.push_back(iApplication); return list; }
        list.push_back(iComponent);
        if (hasAction(t)) list.push_back(iAction);
        if (hasValue(t)) list.push_back(iValue);
        return list;
    }

    // Writes one property value inside an already opened variant.
    bool property(d::Writer& w, const Target& t, std::string_view interface, std::string_view key, bool variant) {
        const auto open = [&](const char* signature) { if (variant) w.open(d::typeVariant, signature); };
        const auto close = [&] { if (variant) w.close(); };
        if (interface == iAccessible) {
            if (key == "Name") { open("s"); w.string(name(t)); close(); return true; }
            if (key == "Description" || key == "Locale" || key == "HelpText") { open("s"); w.string(""); close(); return true; }
            if (key == "Parent") { open("(so)"); parent(w, t); close(); return true; }
            if (key == "ChildCount") { open("i"); w.int32(childCount(t)); close(); return true; }
            if (key == "AccessibleId") { open("s"); w.string(t.kind == Kind::control ? std::to_string(t.node.identity) : t.kind == Kind::frame ? "editor" : "root"); close(); return true; }
            if (key == "version") { open("u"); w.uint32(1); close(); return true; }
        }
        if (interface == iApplication && t.kind == Kind::root) {
            if (key == "ToolkitName") { open("s"); w.string("Cell"); close(); return true; }
            if (key == "Version" || key == "ToolkitVersion") { open("s"); w.string("0.2.0"); close(); return true; }
            if (key == "AtspiVersion") { open("s"); w.string("2.1"); close(); return true; }
            if (key == "InterfaceVersion" || key == "version") { open("u"); w.uint32(1); close(); return true; }
            if (key == "Id") { open("i"); w.int32(applicationId); close(); return true; }
        }
        if (interface == iValue && hasValue(t)) {
            if (key == "MinimumValue") { open("d"); w.real(t.node.minimum); close(); return true; }
            if (key == "MaximumValue") { open("d"); w.real(t.node.maximum); close(); return true; }
            if (key == "MinimumIncrement") { open("d"); w.real((t.node.maximum - t.node.minimum) / 100); close(); return true; }
            if (key == "CurrentValue") { open("d"); w.real(t.node.current); close(); return true; }
            if (key == "Text") { open("s"); w.string(t.node.value); close(); return true; }
            if (key == "version") { open("u"); w.uint32(1); close(); return true; }
        }
        if (interface == iAction && hasAction(t)) {
            if (key == "NActions") { open("i"); w.int32(1); close(); return true; }
            if (key == "version") { open("u"); w.uint32(1); close(); return true; }
        }
        return false;
    }
    std::vector<const char*> propertyNames(std::string_view interface, const Target& t) const {
        if (interface == iAccessible) return {"Name", "Description", "Parent", "ChildCount", "Locale", "AccessibleId", "HelpText"};
        if (interface == iApplication && t.kind == Kind::root) return {"ToolkitName", "Version", "ToolkitVersion", "AtspiVersion", "InterfaceVersion", "Id"};
        if (interface == iValue && hasValue(t)) return {"MinimumValue", "MaximumValue", "MinimumIncrement", "CurrentValue", "Text"};
        if (interface == iAction && hasAction(t)) return {"NActions"};
        return {};
    }

    bool perform(const Target& t, AccessibleAction action, double value = 0) {
        if (t.kind != Kind::control || !editor) return false;
        const bool done = model.perform(*editor, t.node.identity, action, value);
        if (done) refresh();
        return done;
    }

    d::Handled handle(d::Message* message) {
        if (d::api().messageGetType(message) != d::messageMethodCall) return d::Handled::notYet;
        const std::string path = d::api().messageGetPath(message) ? d::api().messageGetPath(message) : "";
        const std::string interface = d::api().messageGetInterface(message) ? d::api().messageGetInterface(message) : "";
        const std::string member = d::api().messageGetMember(message) ? d::api().messageGetMember(message) : "";
        const auto target = resolve(path);
        if (target.kind == Kind::none) { error(message, "org.freedesktop.DBus.Error.UnknownObject", "No such accessible"); return d::Handled::yes; }
        d::Reader in(message);

        if (interface == iProperties) {
            if (member == "Get") {
                const auto iface = in.string(), key = in.string();
                bool found = false;
                if (in.ok) {
                    auto* out = d::api().newMethodReturn(message);
                    d::Writer w(out);
                    found = property(w, target, iface, key, true);
                    if (found) d::api().connectionSend(connection, out, nullptr);
                    d::api().messageUnref(out);
                }
                if (!found) error(message, "org.freedesktop.DBus.Error.UnknownProperty", "No such property");
                return d::Handled::yes;
            }
            if (member == "GetAll") {
                const auto iface = in.string();
                reply(message, [&](d::Writer& w) {
                    w.open(d::typeArray, "{sv}");
                    for (const char* key : propertyNames(iface, target)) {
                        w.open(d::typeDictEntry).string(key);
                        property(w, target, iface, key, true);
                        w.close();
                    }
                    w.close();
                });
                return d::Handled::yes;
            }
            if (member == "Set") {
                const auto iface = in.string(), key = in.string();
                if (iface == iApplication && key == "Id" && target.kind == Kind::root) {
                    applicationId = std::int32_t(in.real());
                    reply(message, {});
                } else if (iface == iValue && key == "CurrentValue" && hasValue(target)) {
                    const double value = in.real();
                    if (in.ok && perform(target, AccessibleAction::setValue, value)) reply(message, {});
                    else error(message, "org.freedesktop.DBus.Error.InvalidArgs", "Value refused");
                } else error(message, "org.freedesktop.DBus.Error.PropertyReadOnly", "Read-only property");
                return d::Handled::yes;
            }
        }
        if (interface == iIntrospectable && member == "Introspect") {
            reply(message, [&](d::Writer& w) {
                std::string xml = "<node>";
                for (const char* name : interfaces(target)) xml += std::string("<interface name=\"") + name + "\"/>";
                xml += "</node>";
                w.string(xml);
            });
            return d::Handled::yes;
        }
        if (interface == iAccessible || interface.empty()) {
            const auto current = snapshot();
            if (member == "GetRole") { reply(message, [&](d::Writer& w) { w.uint32(role(target)); }); return d::Handled::yes; }
            if (member == "GetRoleName" || member == "GetLocalizedRoleName") { reply(message, [&](d::Writer& w) { w.string(roleName(role(target))); }); return d::Handled::yes; }
            if (member == "GetChildCount") { reply(message, [&](d::Writer& w) { w.int32(childCount(target)); }); return d::Handled::yes; }
            if (member == "GetChildAtIndex") {
                const auto index = in.int32();
                reply(message, [&](d::Writer& w) {
                    if (target.kind == Kind::root && index == 0) w.reference(bus, framePath);
                    else if (target.kind == Kind::frame && current && index >= 0 && std::size_t(index) < current->nodes.size())
                        w.reference(bus, controlPath(current->nodes[std::size_t(index)].identity));
                    else w.reference("", nullPath);
                });
                return d::Handled::yes;
            }
            if (member == "GetChildren") {
                reply(message, [&](d::Writer& w) {
                    w.open(d::typeArray, "(so)");
                    if (target.kind == Kind::root) w.reference(bus, framePath);
                    if (target.kind == Kind::frame && current)
                        for (const auto& node : current->nodes) w.reference(bus, controlPath(node.identity));
                    w.close();
                });
                return d::Handled::yes;
            }
            if (member == "GetIndexInParent") {
                reply(message, [&](d::Writer& w) { w.int32(target.kind == Kind::control ? std::int32_t(target.index) : target.kind == Kind::frame ? 0 : -1); });
                return d::Handled::yes;
            }
            if (member == "GetState") {
                const auto bits = states(target);
                reply(message, [&](d::Writer& w) { w.open(d::typeArray, "u").uint32(bits[0]).uint32(bits[1]).close(); });
                return d::Handled::yes;
            }
            if (member == "GetInterfaces") {
                reply(message, [&](d::Writer& w) { w.open(d::typeArray, "s"); for (const char* name : interfaces(target)) w.string(name); w.close(); });
                return d::Handled::yes;
            }
            if (member == "GetApplication") { reply(message, [&](d::Writer& w) { w.reference(bus, rootPath); }); return d::Handled::yes; }
            if (member == "GetRelationSet") { reply(message, [&](d::Writer& w) { w.open(d::typeArray, "(ua(so))").close(); }); return d::Handled::yes; }
            if (member == "GetAttributes") {
                reply(message, [&](d::Writer& w) { w.open(d::typeArray, "{ss}").open(d::typeDictEntry).string("toolkit").string("Cell").close().close(); });
                return d::Handled::yes;
            }
        }
        if (interface == iApplication && target.kind == Kind::root && member == "GetLocale") {
            reply(message, [&](d::Writer& w) { w.string(""); });
            return d::Handled::yes;
        }
        if (interface == iComponent && target.kind != Kind::root) {
            const Rect bounds = target.kind == Kind::frame ? frameBounds() : target.node.bounds;
            if (member == "GetExtents") {
                const auto box = extents(bounds, in.uint32());
                reply(message, [&](d::Writer& w) { w.open(d::typeStruct).int32(box.x).int32(box.y).int32(box.width).int32(box.height).close(); });
                return d::Handled::yes;
            }
            if (member == "GetPosition") {
                const auto box = extents(bounds, in.uint32());
                reply(message, [&](d::Writer& w) { w.int32(box.x).int32(box.y); });
                return d::Handled::yes;
            }
            if (member == "GetSize") {
                const auto box = extents(bounds, coordScreen);
                reply(message, [&](d::Writer& w) { w.int32(box.width).int32(box.height); });
                return d::Handled::yes;
            }
            if (member == "Contains" || member == "GetAccessibleAtPoint") {
                const int x = in.int32(), y = in.int32();
                const auto type = in.uint32();
                const auto base = extents({0, 0, 0, 0}, type);
                const Point logical{(x - base.x) / scale, (y - base.y) / scale};
                if (member == "Contains") {
                    reply(message, [&](d::Writer& w) { w.boolean(bounds.contains(logical)); });
                    return d::Handled::yes;
                }
                const auto current = snapshot();
                const auto* hit = target.kind == Kind::frame && current ? current->hitTest(logical) : nullptr;
                reply(message, [&](d::Writer& w) {
                    if (hit) w.reference(bus, controlPath(hit->identity));
                    else w.reference("", nullPath);
                });
                return d::Handled::yes;
            }
            if (member == "GetLayer") { reply(message, [&](d::Writer& w) { w.uint32(3); }); return d::Handled::yes; }  // widget layer
            if (member == "GetMDIZOrder") { reply(message, [&](d::Writer& w) { w.int16(0); }); return d::Handled::yes; }
            if (member == "GetAlpha") { reply(message, [&](d::Writer& w) { w.real(1); }); return d::Handled::yes; }
            if (member == "GrabFocus") {
                const bool done = perform(target, AccessibleAction::focus);
                reply(message, [&](d::Writer& w) { w.boolean(done); });
                return d::Handled::yes;
            }
        }
        if (interface == iAction && hasAction(target)) {
            const char* verb = target.node.role == ControlInfo::Role::choice ? "select" : target.node.checkable ? "toggle" : "click";
            if (member == "GetName" || member == "GetLocalizedName" || member == "GetDescription" || member == "GetKeyBinding") {
                const auto index = in.int32();
                reply(message, [&](d::Writer& w) {
                    w.string(index != 0 ? "" : member == "GetKeyBinding" ? "" : member == "GetDescription" ? "" : verb);
                });
                return d::Handled::yes;
            }
            if (member == "GetActions") {
                reply(message, [&](d::Writer& w) { w.open(d::typeArray, "(sss)").open(d::typeStruct).string(verb).string("").string("").close().close(); });
                return d::Handled::yes;
            }
            if (member == "DoAction") {
                const auto index = in.int32();
                const bool done = index == 0 && perform(target, AccessibleAction::activate);
                reply(message, [&](d::Writer& w) { w.boolean(done); });
                return d::Handled::yes;
            }
        }
        error(message, "org.freedesktop.DBus.Error.UnknownMethod", "Method not supported by this accessible");
        return d::Handled::yes;
    }

    // Event.Object/Event.Window/Event.Focus signals share one argument shape:
    // (detail string, detail1, detail2, any_data variant, properties).
    template <class Data> void emit(const std::string& path, const char* interface, const char* member, const char* detail,
                                    std::int32_t one, std::int32_t two, const char* dataSignature, Data&& data) {
        auto* signal = d::api().newSignal(path.c_str(), interface, member);
        if (!signal) return;
        {
            d::Writer w(signal);
            w.string(detail).int32(one).int32(two).open(d::typeVariant, dataSignature);
            data(w);
            w.close().open(d::typeArray, "{sv}").close();
        }
        d::api().connectionSend(connection, signal, nullptr);
        d::api().messageUnref(signal);
    }
    void emitInt(const std::string& path, const char* interface, const char* member, const char* detail, std::int32_t one) {
        emit(path, interface, member, detail, one, 0, "i", [](d::Writer& w) { w.int32(0); });
    }

    void refresh() {
        if (!editor) return;
        const auto events = model.refresh(*editor, scale);
        const auto current = snapshot();
        for (const auto& event : events) {
            if (event.change == AccessibilityChange::structure) {
                emit(framePath, "org.a11y.atspi.Event.Object", "ChildrenChanged", "add", 0, 0, "(so)",
                     [&](d::Writer& w) { w.reference(bus, framePath); });
                continue;
            }
            if (!event.identity) {
                if (event.change == AccessibilityChange::name && current)
                    emit(framePath, "org.a11y.atspi.Event.Object", "PropertyChange", "accessible-name", 0, 0, "s",
                         [&](d::Writer& w) { w.string(current->title); });
                continue;
            }
            const auto* node = current ? current->find(event.identity) : nullptr;
            if (!node) continue;
            const auto path = controlPath(node->identity);
            switch (event.change) {
            case AccessibilityChange::focus:
                if (focused) {
                    emitInt(path, "org.a11y.atspi.Event.Object", "StateChanged", "focused", 1);
                    emitInt(path, "org.a11y.atspi.Event.Focus", "Focus", "", 0);
                }
                break;
            case AccessibilityChange::value:
                if (node->hasRange)
                    emit(path, "org.a11y.atspi.Event.Object", "PropertyChange", "accessible-value", 0, 0, "d",
                         [&](d::Writer& w) { w.real(node->current); });
                if (node->checkable) emitInt(path, "org.a11y.atspi.Event.Object", "StateChanged", "checked", node->checked ? 1 : 0);
                break;
            case AccessibilityChange::name:
                emit(path, "org.a11y.atspi.Event.Object", "PropertyChange", "accessible-name", 0, 0, "s", [&](d::Writer& w) { w.string(node->name); });
                break;
            case AccessibilityChange::state:
                emitInt(path, "org.a11y.atspi.Event.Object", "StateChanged", "enabled", node->enabled ? 1 : 0);
                emitInt(path, "org.a11y.atspi.Event.Object", "StateChanged", "sensitive", node->enabled ? 1 : 0);
                break;
            case AccessibilityChange::bounds:
            case AccessibilityChange::structure:
                break;
            }
        }
    }
};

namespace {
d::Handled onMessage(d::Connection*, d::Message* message, void* data) {
    return static_cast<AtspiBridge::State*>(data)->handle(message);
}
const d::ObjectVTable vtable{nullptr, &onMessage, nullptr, nullptr, nullptr, nullptr};

// Finds the accessibility bus. Never activates a service: when nothing on
// the session bus owns org.a11y.Bus, accessibility is simply off.
std::string accessibilityBus(std::string& reason) {
    if (const char* explicitAddress = std::getenv("AT_SPI_BUS_ADDRESS"); explicitAddress && *explicitAddress) return explicitAddress;
    const auto& a = d::api();
    d::Error error{};
    a.errorInit(&error);
    auto* session = a.busGetPrivate(0 /* DBUS_BUS_SESSION */, &error);
    if (!session) { a.errorFree(&error); reason = "no session bus"; return {}; }
    a.setExitOnDisconnect(session, 0);
    struct Close { d::Connection* c; ~Close() { d::api().connectionClose(c); d::api().connectionUnref(c); } } close{session};
    const auto call = [&](const char* destination, const char* path, const char* interface, const char* member,
                          const std::function<void(d::Writer&)>& args) -> d::Message* {
        auto* request = a.newMethodCall(destination, path, interface, member);
        if (!request) return nullptr;
        if (args) { d::Writer w(request); args(w); }
        auto* response = a.sendWithReplyAndBlock(session, request, 500, &error);
        a.messageUnref(request);
        if (a.errorIsSet(&error)) { a.errorFree(&error); a.errorInit(&error); }
        return response;
    };
    std::uint32_t owned{};
    if (auto* r = call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                       [](d::Writer& w) { w.string("org.a11y.Bus"); })) {
        d::Iter iter{};
        if (a.iterInit(r, &iter) && a.iterGetArgType(&iter) == d::typeBoolean) a.iterGetBasic(&iter, &owned);
        a.messageUnref(r);
    }
    if (!owned) { reason = "no accessibility bus is running"; return {}; }
    bool enabled = false;
    for (const char* property : {"IsEnabled", "ScreenReaderEnabled"}) {
        if (auto* r = call("org.a11y.Bus", "/org/a11y/bus", iProperties, "Get", [&](d::Writer& w) { w.string("org.a11y.Status").string(property); })) {
            d::Iter iter{}, inner{};
            if (a.iterInit(r, &iter) && a.iterGetArgType(&iter) == d::typeVariant) {
                a.iterRecurse(&iter, &inner);
                std::uint32_t value{};
                if (a.iterGetArgType(&inner) == d::typeBoolean) { a.iterGetBasic(&inner, &value); enabled = enabled || value; }
            }
            a.messageUnref(r);
        }
    }
    if (!enabled) { reason = "accessibility is turned off for this session"; return {}; }
    std::string address;
    if (auto* r = call("org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", {})) {
        d::Reader reader(r);
        address = reader.string();
        a.messageUnref(r);
    }
    if (address.empty()) reason = "the accessibility bus did not report an address";
    return address;
}
} // namespace

AtspiBridge::AtspiBridge(std::unique_ptr<State> state) : state_(std::move(state)) {}
AtspiBridge::~AtspiBridge() = default;
void AtspiBridge::announce(const Editor::Announcement& message) {
    auto& s = *state_;
    // detail1 is the politeness (ATSPI_LIVE_POLITE 1, ATSPI_LIVE_ASSERTIVE 2).
    s.emit(framePath, "org.a11y.atspi.Event.Object", "Announcement", "",
           message.politeness == Editor::Politeness::assertive ? 2 : 1, 0, "s", [&](d::Writer& w) { w.string(message.text); });
    d::api().connectionFlush(s.connection);
}

const std::string& AtspiBridge::busName() const noexcept { return state_->bus; }
bool AtspiBridge::registered() const noexcept { return state_->registered; }

std::unique_ptr<AtspiBridge> AtspiBridge::create(Display* display, ::Window window, const Editor& editor, std::string& reason) {
    if (const char* disabled = std::getenv("CELL_ACCESSIBILITY"); disabled && !std::strcmp(disabled, "0")) { reason = "disabled by CELL_ACCESSIBILITY=0"; return nullptr; }
    const auto& a = d::api();
    if (!a.loaded) { reason = "libdbus-1.so.3 is not available"; return nullptr; }
    const auto address = accessibilityBus(reason);
    if (address.empty()) return nullptr;
    d::Error error{};
    a.errorInit(&error);
    auto* connection = a.connectionOpenPrivate(address.c_str(), &error);
    if (!connection) { reason = error.message ? error.message : "could not connect to the accessibility bus"; a.errorFree(&error); return nullptr; }
    a.setExitOnDisconnect(connection, 0);
    if (!a.busRegister(connection, &error)) {
        reason = "could not register on the accessibility bus";
        a.errorFree(&error);
        a.connectionClose(connection);
        a.connectionUnref(connection);
        return nullptr;
    }
    auto state = std::make_unique<State>();
    state->display = display;
    state->window = window;
    state->connection = connection;
    state->bus = a.busGetUniqueName(connection);
    if (!a.tryRegisterFallback(connection, prefix, &vtable, state.get(), &error)) {
        reason = "could not export accessible objects";
        a.errorFree(&error);
        return nullptr;  // State's destructor closes the connection
    }
    state->model.refresh(editor, 1);
    // Register with the AT-SPI registry. On a bare bus (tests) there is no
    // registry; the objects are still served to any client that asks.
    auto* embed = a.newMethodCall("org.a11y.atspi.Registry", rootPath, "org.a11y.atspi.Socket", "Embed");
    if (embed) {
        { d::Writer w(embed); w.reference(state->bus, rootPath); }
        if (auto* response = a.sendWithReplyAndBlock(connection, embed, 1000, &error)) {
            d::Iter iter{}, inner{};
            if (a.iterInit(response, &iter) && a.iterGetArgType(&iter) == d::typeStruct) {
                a.iterRecurse(&iter, &inner);
                const char* busName{};
                const char* path{};
                a.iterGetBasic(&inner, &busName);
                a.iterNext(&inner);
                a.iterGetBasic(&inner, &path);
                state->registryBus = busName ? busName : "";
                state->registryPath = path ? path : nullPath;
                state->registered = true;
            }
            a.messageUnref(response);
        } else a.errorFree(&error);
        a.messageUnref(embed);
    }
    return std::unique_ptr<AtspiBridge>(new AtspiBridge(std::move(state)));
}

void AtspiBridge::poll(Editor& editor, double contentScale, bool focused) {
    auto& s = *state_;
    const auto& a = d::api();
    s.editor = &editor;
    s.scale = contentScale > 0 ? contentScale : 1;
    s.focused = focused;
    // Non-blocking: read what has arrived, answer it, flush the replies.
    a.readWrite(s.connection, 0);
    while (a.dispatch(s.connection) == 0 /* DBUS_DISPATCH_DATA_REMAINS */) {}
    s.refresh();
    if (focused != s.wasFocused) {
        s.wasFocused = focused;
        s.emit(framePath, "org.a11y.atspi.Event.Window", focused ? "Activate" : "Deactivate", "", 0, 0, "i", [](d::Writer& w) { w.int32(0); });
        s.emitInt(framePath, "org.a11y.atspi.Event.Object", "StateChanged", "active", focused ? 1 : 0);
        if (focused) if (const auto current = s.snapshot(); current && current->focused) {
            const auto path = controlPath(current->focused);
            s.emitInt(path, "org.a11y.atspi.Event.Object", "StateChanged", "focused", 1);
            s.emitInt(path, "org.a11y.atspi.Event.Focus", "Focus", "", 0);
        }
    }
    a.connectionFlush(s.connection);
    s.editor = nullptr;
}

} // namespace cell::ui::detail
