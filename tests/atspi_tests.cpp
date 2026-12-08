// Original Cell Framework implementation; see LICENSE.
// Drives Cell's AT-SPI provider from separate D-Bus client processes
// (gdbus), the way Orca reaches an application, while the editor's GUI loop
// keeps running. Uses a private session bus as the accessibility bus.
#include <cell/ui.hpp>
#include "atspi_bridge.hpp"
#include <X11/Xlib.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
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
bool onPath(const char* program) {
    const char* path = std::getenv("PATH");
    std::string list = path ? path : "/usr/bin:/bin";
    std::size_t start = 0;
    while (start <= list.size()) {
        const auto end = list.find(':', start);
        const auto dir = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty() && access((dir + "/" + program).c_str(), X_OK) == 0) return true;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

struct Panel final : ui::Editor {
    double gain = -6;
    bool bypass{};
    std::uint64_t focus{};
    std::vector<ui::ControlInfo> list;
    void paint(ui::Canvas& canvas, ui::Rect bounds) override { canvas.fill(bounds, ui::Color{0xff202830}); }
    bool pointer(const ui::PointerEvent&) override { return false; }
    const char* title() const noexcept override { return "Cell AT-SPI Test"; }
    std::span<const ui::ControlInfo> controls() const noexcept override { return list; }
    std::uint64_t focusedControl() const noexcept override { return focus; }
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
        if (id == 11 && action == ui::AccessibleAction::activate) { bypass = !bypass; rebuild(); return true; }
        if (action == ui::AccessibleAction::focus) { focus = id; return true; }
        return false;
    }
};

// Runs a command while `pump` keeps the provider answering; returns stdout.
struct Result { int status; std::string output; };
Result run(const std::vector<std::string>& command, const std::function<void()>& pump, int seconds = 10) {
    int pipeFds[2];
    need(pipe(pipeFds) == 0, "pipe failed");
    const pid_t child = fork();
    need(child >= 0, "fork failed");
    if (child == 0) {
        dup2(pipeFds[1], 1);
        dup2(pipeFds[1], 2);
        close(pipeFds[0]);
        close(pipeFds[1]);
        std::vector<char*> args;
        for (const auto& part : command) args.push_back(const_cast<char*>(part.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    close(pipeFds[1]);
    fcntl(pipeFds[0], F_SETFL, O_NONBLOCK);
    std::string output;
    int status = -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    for (;;) {
        pump();
        char buffer[4096];
        for (ssize_t n; (n = read(pipeFds[0], buffer, sizeof buffer)) > 0;) output.append(buffer, std::size_t(n));
        if (waitpid(child, &status, WNOHANG) == child) break;
        if (std::chrono::steady_clock::now() > deadline) { kill(child, SIGKILL); waitpid(child, &status, 0); output += "\n<timeout>"; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (char buffer[4096]; ;) { const auto n = read(pipeFds[0], buffer, sizeof buffer); if (n <= 0) break; output.append(buffer, std::size_t(n)); }
    close(pipeFds[0]);
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, output};
}

struct Client {
    std::string address, bus;
    std::function<void()> pump;
    Result call(const std::string& path, const std::string& method, std::vector<std::string> args = {}) {
        std::vector<std::string> command{"gdbus", "call", "--address", address, "--dest", bus, "--object-path", path, "--method", method};
        for (auto& arg : args) command.push_back(std::move(arg));
        return run(command, pump);
    }
    std::string value(const std::string& path, const std::string& method, std::vector<std::string> args = {}) {
        const auto result = call(path, method, std::move(args));
        need(result.status == 0, method + " on " + path + " failed: " + result.output);
        return result.output;
    }
};
bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void exercise(Display* display) {
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    need(address && *address, "no private bus");
    ::setenv("AT_SPI_BUS_ADDRESS", address, 1);

    Panel panel;
    panel.rebuild();
    const auto window = XCreateSimpleWindow(display, DefaultRootWindow(display), 40, 30, 300, 200, 0, 0, 0);
    XMapWindow(display, window);
    XSync(display, False);
    std::string reason;
    auto bridge = detail::AtspiBridge::create(display, window, panel, reason);
    need(bridge != nullptr, "the provider did not start: " + reason);
    need(!bridge->registered(), "a bare test bus has no registry");
    bool focused = false;
    Client client{address, bridge->busName(), [&] {
        panel.tick();
        bridge->poll(panel, 1, focused);
        for (const auto& message : panel.takeAnnouncements()) bridge->announce(message);
    }};

    const std::string root = "/org/a11y/atspi/accessible/root", frame = "/org/a11y/atspi/accessible/editor";
    const std::string gain = "/org/a11y/atspi/accessible/c000000000000000a", bypass = "/org/a11y/atspi/accessible/c000000000000000b";
    need(contains(client.value(root, "org.a11y.atspi.Accessible.GetRole"), "uint32 75"), "the root is an application");
    need(contains(client.value(root, "org.freedesktop.DBus.Properties.Get", {"org.a11y.atspi.Application", "ToolkitName"}), "'Cell'"), "toolkit name");
    need(contains(client.value(root, "org.a11y.atspi.Accessible.GetChildren"), frame), "the application holds the editor frame");
    need(contains(client.value(frame, "org.a11y.atspi.Accessible.GetRole"), "uint32 23"), "the editor is a frame");
    need(contains(client.value(frame, "org.freedesktop.DBus.Properties.Get", {"org.a11y.atspi.Accessible", "Name"}), "'Cell AT-SPI Test'"), "frame name is the title");
    const auto children = client.value(frame, "org.a11y.atspi.Accessible.GetChildren");
    need(contains(children, gain) && contains(children, bypass), "the frame lists both controls: " + children);
    need(contains(client.value(gain, "org.a11y.atspi.Accessible.GetRole"), "uint32 51"), "the gain control is a slider");
    need(contains(client.value(bypass, "org.a11y.atspi.Accessible.GetRole"), "uint32 62"), "the bypass control is a toggle button");
    need(contains(client.value(gain, "org.freedesktop.DBus.Properties.Get", {"org.a11y.atspi.Accessible", "Name"}), "'Gain'"), "control name");
    need(contains(client.value(gain, "org.freedesktop.DBus.Properties.Get", {"org.a11y.atspi.Value", "CurrentValue"}), "-6.0"), "current value");
    need(contains(client.value(gain, "org.freedesktop.DBus.Properties.Get", {"org.a11y.atspi.Value", "Text"}), "'-6 dB'"), "value text");
    need(contains(client.value(gain, "org.a11y.atspi.Accessible.GetInterfaces"), "org.a11y.atspi.Value"), "sliders expose Value");
    need(contains(client.value(bypass, "org.a11y.atspi.Accessible.GetInterfaces"), "org.a11y.atspi.Action"), "buttons expose Action");

    client.value(gain, "org.freedesktop.DBus.Properties.Set", {"org.a11y.atspi.Value", "CurrentValue", "<-20.0>"});
    need(panel.gain == -20, "setting CurrentValue reaches the editor");
    need(client.call(gain, "org.freedesktop.DBus.Properties.Set", {"org.a11y.atspi.Value", "CurrentValue", "<40.0>"}).status != 0, "out-of-range values are refused");
    need(panel.gain == -20, "a refused value does not reach the editor");

    // Value and state change events while an AT listens.
    std::string monitorOutput;
    {
        int pipeFds[2];
        need(pipe(pipeFds) == 0, "pipe failed");
        const pid_t monitor = fork();
        if (monitor == 0) {
            dup2(pipeFds[1], 1);
            close(pipeFds[0]);
            close(pipeFds[1]);
            const std::string rule = "type='signal',sender='" + client.bus + "'";
            execlp("dbus-monitor", "dbus-monitor", "--address", address, rule.c_str(), nullptr);
            _exit(127);
        }
        close(pipeFds[1]);
        fcntl(pipeFds[0], F_SETFL, O_NONBLOCK);
        const auto pump = [&] {
            client.pump();
            char buffer[4096];
            for (ssize_t n; (n = read(pipeFds[0], buffer, sizeof buffer)) > 0;) monitorOutput.append(buffer, std::size_t(n));
        };
        for (int i = 0; i < 50; ++i) { pump(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }  // monitor subscribed
        need(contains(client.value(bypass, "org.a11y.atspi.Action.DoAction", {"0"}), "true"), "DoAction succeeds");
        need(panel.bypass, "DoAction reaches the editor");
        panel.gain = -3;
        panel.focus = 10;
        focused = true;
        panel.announce("Preset Warm Tape loaded");
        panel.announce("Output clipping", ui::Editor::Politeness::assertive);
        for (int i = 0; i < 50; ++i) { pump(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        kill(monitor, SIGTERM);
        waitpid(monitor, nullptr, 0);
        pump();
        close(pipeFds[0]);
    }
    need(contains(monitorOutput, "accessible-value"), "value changes are announced");
    need(contains(monitorOutput, "\"checked\""), "toggle state changes are announced");
    need(contains(monitorOutput, "Activate"), "window activation is announced");
    need(contains(monitorOutput, "\"focused\""), "focus changes are announced");
    {
        const auto polite = monitorOutput.find("member=Announcement");
        need(polite != std::string::npos, "announcements are sent as AT-SPI Announcement events");
        const auto text = monitorOutput.find("Preset Warm Tape loaded", polite);
        need(text != std::string::npos, "the announcement carries its text");
        need(contains(monitorOutput.substr(polite, text - polite), "int32 1"), "polite announcements have politeness 1");
        const auto assertive = monitorOutput.find("member=Announcement", text);
        const auto clip = monitorOutput.find("Output clipping", assertive);
        need(assertive != std::string::npos && clip != std::string::npos, "the assertive announcement follows");
        need(contains(monitorOutput.substr(assertive, clip - assertive), "int32 2"), "assertive announcements have politeness 2");
    }

    const auto state = client.value(bypass, "org.a11y.atspi.Accessible.GetState");
    // gdbus prints the state set as "([uint32 <low word>, <high word>],)".
    const auto word = state.find("uint32 ");
    need(word != std::string::npos, "state set: " + state);
    const auto bits = std::stoul(state.substr(word + 7));
    need((bits & (1u << 4)) && (bits & (1u << 8)), "the toggle reports checked and enabled: " + state);

    int originX{}, originY{};
    ::Window child{};
    XTranslateCoordinates(display, window, DefaultRootWindow(display), 0, 0, &originX, &originY, &child);
    const auto extents = client.value(gain, "org.a11y.atspi.Component.GetExtents", {"0"});
    const auto expected = "(" + std::to_string(originX + 20) + ", " + std::to_string(originY + 20) + ", 60, 60)";
    need(contains(extents, expected), "screen extents " + extents + " expected " + expected);
    const auto hit = client.value(frame, "org.a11y.atspi.Component.GetAccessibleAtPoint",
                                  {std::to_string(originX + 30), std::to_string(originY + 30), "0"});
    need(contains(hit, gain), "hit testing finds the control: " + hit);
    need(client.call("/org/a11y/atspi/accessible/c00000000000000ff", "org.a11y.atspi.Accessible.GetRole").status != 0, "unknown objects are errors");

    bridge.reset();
    XDestroyWindow(display, window);
    std::cout << "PASS AT-SPI provider: tree, roles, names, values, Set, DoAction, states, extents, hit testing, events and announcements\n";
}

// The Window owns a provider when accessibility is on.
void windowRegisters(Display* display) {
    Panel panel;
    panel.rebuild();
    ui::Window window(panel);
    need(window.open(0, 300, 200), "window open failed");
    window.show(true);
    const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    const auto names = run({"gdbus", "call", "--address", address, "--dest", "org.freedesktop.DBus", "--object-path", "/org/freedesktop/DBus",
                            "--method", "org.freedesktop.DBus.ListNames"}, [&] { window.poll(); });
    bool found = false;
    for (std::size_t at = 0; (at = names.output.find("':", at)) != std::string::npos; ++at) {
        const auto end = names.output.find('\'', at + 1);
        const auto name = names.output.substr(at + 1, end - at - 1);
        const auto title = run({"gdbus", "call", "--address", address, "--dest", name, "--object-path", "/org/a11y/atspi/accessible/editor",
                                "--method", "org.freedesktop.DBus.Properties.Get", "org.a11y.atspi.Accessible", "Name"}, [&] { window.poll(); }, 3);
        if (title.status == 0 && contains(title.output, "Cell AT-SPI Test")) { found = true; break; }
    }
    need(found, "an open Window serves its editor over AT-SPI");
    window.close();
    (void)display;
    std::cout << "PASS Window integration: the editor is reachable over AT-SPI while open\n";
}
} // namespace

int main(int argc, char** argv) {
    (void)argc;
    try {
        if (!std::getenv("DISPLAY")) { std::cout << "SKIP AT-SPI: no X display\n"; return 0; }
        if (!onPath("gdbus") || !onPath("dbus-monitor")) { std::cout << "SKIP AT-SPI: gdbus and dbus-monitor are required\n"; return 0; }
        if (!std::getenv("CELL_ATSPI_TEST_BUS")) {
            // Re-run inside a private bus so the test never touches the
            // user's real session or accessibility bus.
            if (!onPath("dbus-run-session")) { std::cout << "SKIP AT-SPI: dbus-run-session is required\n"; return 0; }
            ::setenv("CELL_ATSPI_TEST_BUS", "1", 1);
            execlp("dbus-run-session", "dbus-run-session", "--", argv[0], nullptr);
            std::cerr << "FAIL could not start a private bus\n";
            return 1;
        }
        Display* display = XOpenDisplay(nullptr);
        need(display != nullptr, "the X display could not be opened");
        exercise(display);
        windowRegisters(display);
        XCloseDisplay(display);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
