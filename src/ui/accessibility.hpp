// Original Cell Framework implementation; see LICENSE.
#pragma once
// Platform-neutral half of Cell's screen-reader support. The native
// providers (UI Automation on Windows, NSAccessibility on macOS, AT-SPI on
// Linux) only translate this model into each platform's API:
//
//  * AccessibilityModel::refresh runs on the GUI thread, reads the editor's
//    Editor::controls() / focusedControl() and publishes an immutable
//    snapshot. It returns the changes since the previous snapshot so the
//    provider can raise focus, value, name, state and structure events.
//  * Snapshots are shared_ptr<const>, so providers that are called on other
//    threads (UI Automation) read them without touching the editor.
//  * Actions requested from other threads are queued and performed on the
//    GUI thread by drain(); providers already on the GUI thread call
//    perform() directly.
#include <cell/ui.hpp>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cell::ui::detail {

struct AccessibleNode {
    std::uint64_t identity{};   // unique and non-zero within one snapshot
    ControlInfo::Role role{};
    std::string name;           // accessibleName, else label, else a role name
    std::string value;          // valueText (+ unit), else the number
    std::string unit;
    Rect bounds;                // logical editor coordinates
    bool enabled = true;
    bool hasRange{};            // slider/textbox with a numeric range
    double current{}, minimum{}, maximum{};
    bool checkable{};           // button/choice that reports a state
    bool checked{};
    bool focused{};
};

struct AccessibleSnapshot {
    std::vector<AccessibleNode> nodes;  // reading and navigation order
    std::uint64_t focused{};
    std::string title;
    Rect bounds;                        // the editor's logical bounds
    double contentScale = 1;
    std::uint64_t generation{};         // increments when nodes are added or removed
    const AccessibleNode* find(std::uint64_t identity) const noexcept;
    std::ptrdiff_t indexOf(std::uint64_t identity) const noexcept;
    // Topmost control under a logical point. Group regions only win when no
    // interactive control contains the point.
    const AccessibleNode* hitTest(Point logical) const noexcept;
};

enum class AccessibilityChange { structure, focus, value, name, state, bounds };
struct AccessibilityEvent {
    AccessibilityChange change{};
    std::uint64_t identity{};  // 0 for the editor root (structure, focus to none)
    bool operator==(const AccessibilityEvent&) const = default;
};

// Builds a node from a control. Zero or duplicate identities are replaced
// with a value derived from the parameter, role and position so every node
// keeps a stable, unique identity while the layout stays the same.
std::vector<AccessibleNode> accessibleNodes(std::span<const ControlInfo>);
std::string accessibleValueText(const ControlInfo&);
const char* accessibleRoleName(ControlInfo::Role) noexcept;
// Parses text a screen reader sends as a new value ("440", "-6 dB",
// "12.5%"). Accepts the control's own unit; rejects partial or out-of-range
// input rather than clipping it.
std::optional<double> parseAccessibleValue(const AccessibleNode&, std::string_view text);

class AccessibilityModel {
public:
    // GUI thread. Returns the changes since the previous refresh; the first
    // refresh reports a single structure change.
    std::vector<AccessibilityEvent> refresh(const Editor&, double contentScale);
    // Any thread.
    std::shared_ptr<const AccessibleSnapshot> snapshot() const;
    void request(std::uint64_t identity, AccessibleAction, double value = 0);
    // GUI thread. Performs queued requests; returns true if any was handled.
    bool drain(Editor&);
    // GUI thread. Validates the target against the latest snapshot first.
    bool perform(Editor&, std::uint64_t identity, AccessibleAction, double value = 0);
    // GUI thread. Forget everything, e.g. when the window closes.
    void reset();
private:
    struct Request { std::uint64_t identity; AccessibleAction action; double value; };
    mutable std::mutex mutex_;
    std::shared_ptr<const AccessibleSnapshot> snapshot_;
    std::vector<Request> pending_;
    std::uint64_t generation_{};
};

// CELL_SYSTEM_ACCESSIBILITY override. Returns true and fills `settings`
// when the variable is set (even empty, meaning "all off").
bool systemAccessibilityOverride(SystemAccessibility& settings);

// Tells an editor about system settings only when they change.
class SystemAccessibilityWatch {
public:
    void refresh(Editor& editor) {
        const auto now = systemAccessibility();
        if (known_ && now == last_) return;
        last_ = now;
        known_ = true;
        editor.systemAccessibilityChanged(now);
    }
    void forget() noexcept { known_ = false; }
private:
    SystemAccessibility last_;
    bool known_{};
};

} // namespace cell::ui::detail
