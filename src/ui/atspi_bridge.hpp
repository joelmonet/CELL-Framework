// Original Cell Framework implementation; see LICENSE.
#pragma once
// AT-SPI provider for Cell editors on Linux (Orca and other assistive
// technology). Each open editor registers as a small accessible application:
//   application (root) -> frame (the editor) -> one object per control.
// It connects only when accessibility is on (the session's org.a11y.Status
// reports it, or AT_SPI_BUS_ADDRESS names a bus), so ordinary sessions pay
// nothing. All work happens on the GUI thread inside Window::poll().
#include <cell/ui.hpp>
#include <X11/Xlib.h>
#include <memory>
#include <string>

namespace cell::ui::detail {
class AtspiBridge {
public:
    // Returns null (with `reason`) when accessibility is off or no bus is
    // reachable. CELL_ACCESSIBILITY=0 disables the provider.
    static std::unique_ptr<AtspiBridge> create(Display*, ::Window, const Editor&, std::string& reason);
    ~AtspiBridge();
    AtspiBridge(const AtspiBridge&) = delete;
    AtspiBridge& operator=(const AtspiBridge&) = delete;
    // GUI thread: answers queued requests, refreshes the snapshot and emits
    // events. `focused` is whether the editor window has keyboard focus.
    void poll(Editor&, double contentScale, bool focused);
    // Sends an AT-SPI Announcement from the editor frame (Orca 45+ speaks
    // it; older readers ignore it).
    void announce(const Editor::Announcement&);
    // Unique bus name on the accessibility bus (for tests and diagnostics).
    const std::string& busName() const noexcept;
    // Whether the registry accepted the application (false on a bare bus).
    bool registered() const noexcept;
    struct State;
private:
    explicit AtspiBridge(std::unique_ptr<State>);
    std::unique_ptr<State> state_;
};
}
