// Original Cell Framework implementation; see LICENSE.
#pragma once
// UI Automation provider for Cell editors on Windows (Narrator, NVDA, JAWS).
// The window owns one bridge. It stays dormant, costing nothing per frame,
// until a UI Automation client sends WM_GETOBJECT.
#include <cell/ui.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <memory>

namespace cell::ui::detail {
class UiaBridge {
public:
    // `wake` is a private window message the bridge posts when a screen
    // reader requests an action; the window calls perform() for it.
    UiaBridge(HWND, UINT wake);
    ~UiaBridge();
    UiaBridge(const UiaBridge&) = delete;
    UiaBridge& operator=(const UiaBridge&) = delete;
    // WM_GETOBJECT (GUI thread). Sets `handled` when the request was for UI
    // Automation; the first request builds the snapshot before answering.
    LRESULT getObject(WPARAM, LPARAM, bool& handled, const Editor&, double contentScale);
    // GUI thread, once per frame: refreshes the snapshot and raises events.
    // Returns immediately while no client has connected.
    void update(const Editor&, double contentScale);
    // GUI thread, on the wake message: performs queued actions.
    void perform(Editor&, double contentScale);
    // GUI thread: speaks a message through a UI Automation notification
    // event (Windows 10 1709+). False when no client is listening.
    bool announce(const Editor::Announcement&);
    // WM_DESTROY: disconnects every element handed out to clients.
    void detach();
    bool active() const noexcept;
    struct Shared;  // state shared with the COM elements (uia_bridge.cpp)
private:
    std::shared_ptr<Shared> shared_;
};
}
