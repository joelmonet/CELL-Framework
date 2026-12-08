// Original Cell Framework implementation; see LICENSE.
#pragma once
// Accessibility audit: checks an editor the way a screen-reader or keyboard
// user would meet it, and reports what would get in their way. Runs
// offscreen (no window, no display), so it fits tests and `cell doctor`.
#include <cell/ui.hpp>
#include <cell/ui_theme.hpp>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cell::ui {

struct AccessibilityIssue {
    enum class Severity { error, warning };
    Severity severity{};
    std::string rule;     // stable identifier, e.g. "name", "target-size"
    std::string control;  // the control's name, or its identity when unnamed
    std::string message;
};

struct AccessibilityAudit {
    std::size_t controls{};
    std::vector<AccessibilityIssue> issues;
    std::size_t errors() const noexcept;
    std::size_t warnings() const noexcept;
    bool passed() const noexcept { return errors() == 0; }
    std::string text() const;
    std::string json() const;
};

struct AccessibilityAuditOptions {
    // WCAG 2.2 success criterion 2.5.8 (target size, minimum): 24 x 24.
    double minimumTarget = 24;
    // Tab presses used to look for keyboard focus; 0 skips the check.
    unsigned keyboardSteps = 64;
};

// Paints the editor once offscreen at `size` (its preferred size when zero),
// then checks its controls and keyboard behaviour. The editor receives Tab
// key events and accessible focus requests, so use a fresh instance.
AccessibilityAudit auditAccessibility(Editor&, Point size = {}, AccessibilityAuditOptions = {});

// Checks a control list alone (no painting, no input).
AccessibilityAudit auditControls(std::span<const ControlInfo>, Rect bounds, std::uint64_t focused,
                                 AccessibilityAuditOptions = {});

// WCAG 2.x contrast ratio (1 to 21) of two opaque colours.
double contrastRatio(Color foreground, Color background) noexcept;

// Text and control contrast of a theme: ink and muted text on background,
// panel and surface (4.5:1, WCAG 1.4.3), and accent and edge against the
// surfaces they mark (3:1, WCAG 1.4.11).
AccessibilityAudit auditThemeContrast(const themes::Theme&);

} // namespace cell::ui
