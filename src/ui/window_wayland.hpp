// Original Cell Framework implementation; see LICENSE.
#pragma once
// Top-level editor windows on Wayland (xdg-shell), for standalone apps and
// floating plug-in editors. Hosts that embed editors in their own windows
// still use X11 (XWayland): Wayland has no cross-process embedding.
//
// Frames are drawn by the same Surface and layer compositor as on X11, copied
// into shared-memory buffers and committed with per-rectangle damage. Frames
// follow the compositor's frame callbacks, so a hidden window draws nothing.
#include <cell/ui.hpp>
#include <memory>
#include <string>

namespace cell::ui::detail {
class WaylandWindow {
public:
    // Whether top-level windows should use Wayland: CELL_UI_BACKEND=wayland,
    // or a Wayland session with no X display. CELL_UI_BACKEND=x11 forces X11.
    static bool preferred();
    explicit WaylandWindow(Editor&);
    ~WaylandWindow();
    WaylandWindow(const WaylandWindow&) = delete;
    WaylandWindow& operator=(const WaylandWindow&) = delete;
    bool open(int width, int height, std::string& error);
    void close();
    void show(bool visible);
    bool resize(int width, int height);
    void setSizeLimits(int minWidth, int minHeight, int maxWidth, int maxHeight);
    void poll();
    bool isOpen() const noexcept;
    std::uintptr_t nativeHandle() const noexcept;  // the wl_surface
    double contentScale() const noexcept;
    WindowPresentationStats presentationStats() const;
    void setFrameRateLimit(double);
    int frameInterval() const;
    struct State;
private:
    std::unique_ptr<State> state_;
};
} // namespace cell::ui::detail
