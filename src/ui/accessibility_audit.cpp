// Original Cell Framework implementation; see LICENSE.
#include <cell/ui_accessibility_audit.hpp>
#include "accessibility.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

namespace cell::ui {
namespace {
using Role = ControlInfo::Role;
using Severity = AccessibilityIssue::Severity;

bool interactive(const ControlInfo& c) noexcept { return c.role != Role::group; }
std::string label(const ControlInfo& c) {
    if (!c.accessibleName.empty()) return c.accessibleName;
    if (!c.label.empty()) return c.label;
    return "#" + std::to_string(c.identity) + " (" + detail::accessibleRoleName(c.role) + ")";
}
double channel(std::uint32_t value) noexcept {
    const double c = double(value) / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
double luminance(Color color) noexcept {
    return 0.2126 * channel((color.argb >> 16) & 255) + 0.7152 * channel((color.argb >> 8) & 255) + 0.0722 * channel(color.argb & 255);
}
std::string escape(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    return out;
}
} // namespace

std::size_t AccessibilityAudit::errors() const noexcept {
    return std::size_t(std::ranges::count_if(issues, [](const auto& i) { return i.severity == Severity::error; }));
}
std::size_t AccessibilityAudit::warnings() const noexcept { return issues.size() - errors(); }

std::string AccessibilityAudit::text() const {
    std::string out = "Accessibility: " + std::to_string(controls) + " control(s), " + std::to_string(errors()) + " error(s), " +
                      std::to_string(warnings()) + " warning(s)\n";
    for (const auto& issue : issues)
        out += std::string("  ") + (issue.severity == Severity::error ? "error  " : "warning") + " [" + issue.rule + "] " +
               issue.control + ": " + issue.message + "\n";
    return out;
}

std::string AccessibilityAudit::json() const {
    std::string out = "{\"controls\": " + std::to_string(controls) + ", \"errors\": " + std::to_string(errors()) +
                      ", \"warnings\": " + std::to_string(warnings()) + ", \"issues\": [";
    for (std::size_t i = 0; i < issues.size(); ++i) {
        const auto& issue = issues[i];
        if (i) out += ", ";
        out += std::string("{\"severity\": \"") + (issue.severity == Severity::error ? "error" : "warning") + "\", \"rule\": \"" +
               escape(issue.rule) + "\", \"control\": \"" + escape(issue.control) + "\", \"message\": \"" + escape(issue.message) + "\"}";
    }
    return out + "]}";
}

double contrastRatio(Color foreground, Color background) noexcept {
    const double a = luminance(foreground), b = luminance(background);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

AccessibilityAudit auditControls(std::span<const ControlInfo> controls, Rect bounds, std::uint64_t focused, AccessibilityAuditOptions options) {
    AccessibilityAudit audit;
    audit.controls = controls.size();
    const auto add = [&](Severity severity, const char* rule, const ControlInfo& c, std::string message) {
        audit.issues.push_back({severity, rule, label(c), std::move(message)});
    };
    std::map<std::uint64_t, std::size_t> identities;
    std::map<std::pair<std::string, int>, std::size_t> names;
    char text[160];
    for (const auto& c : controls) {
        if (c.identity) ++identities[c.identity];
        const bool named = !c.accessibleName.empty() || !c.label.empty();
        if (interactive(c) && !named)
            add(Severity::error, "name", c, "has no accessible name; a screen reader announces only its role");
        if (!c.identity)
            add(Severity::warning, "identity", c, "has no stable identity; screen readers may lose their place when the layout changes");
        if (named && interactive(c)) ++names[{label(c), int(c.role)}];
        if (c.role == Role::slider || c.role == Role::textbox) {
            if (c.hasValue && (!std::isfinite(c.minimum) || !std::isfinite(c.maximum) || c.maximum <= c.minimum))
                add(Severity::error, "range", c, "reports a value without a valid range");
            else if (c.hasValue && (!std::isfinite(c.value) || c.value < c.minimum || c.value > c.maximum))
                add(Severity::error, "range", c, "reports a value outside its range");
            if (c.hasValue && c.valueText.empty())
                add(Severity::warning, "value-text", c, "has no value text; a screen reader reads a bare number without its unit");
        }
        if (!(c.bounds.width > 0) || !(c.bounds.height > 0))
            add(Severity::error, "bounds", c, "has no area, so it cannot be found by touch, pointer or screen-reader exploration");
        else if (c.bounds.x < bounds.x - 0.5 || c.bounds.y < bounds.y - 0.5 || c.bounds.x + c.bounds.width > bounds.x + bounds.width + 0.5 ||
                 c.bounds.y + c.bounds.height > bounds.y + bounds.height + 0.5)
            add(Severity::error, "bounds", c, "extends outside the editor");
        else if (interactive(c) && (c.bounds.width < options.minimumTarget || c.bounds.height < options.minimumTarget)) {
            std::snprintf(text, sizeof text, "is %.0f x %.0f; targets should be at least %.0f x %.0f (WCAG 2.5.8)", c.bounds.width,
                          c.bounds.height, options.minimumTarget, options.minimumTarget);
            add(Severity::warning, "target-size", c, text);
        }
    }
    for (const auto& c : controls)
        if (c.identity && identities[c.identity] > 1) {
            add(Severity::error, "identity", c, "shares its identity with another control; actions may reach the wrong one");
            identities[c.identity] = 1;  // report each duplicate once
        }
    for (const auto& [key, count] : names)
        if (count > 1) {
            std::snprintf(text, sizeof text, "%zu %s controls share this name; give each a distinct accessible name", count,
                          detail::accessibleRoleName(Role(key.second)));
            audit.issues.push_back({Severity::warning, "duplicate-name", key.first, text});
        }
    if (focused && std::ranges::none_of(controls, [&](const auto& c) { return c.identity == focused; }))
        audit.issues.push_back({Severity::error, "focus", "#" + std::to_string(focused),
                                "focusedControl() names a control that controls() does not list"});
    return audit;
}

AccessibilityAudit auditAccessibility(Editor& editor, Point size, AccessibilityAuditOptions options) {
    if (!(size.x > 0) || !(size.y > 0)) size = editor.preferredSize();
    const int width = std::clamp(int(std::lround(size.x)), 1, 8192), height = std::clamp(int(std::lround(size.y)), 1, 8192);
    Surface surface;
    surface.resize(width, height);
    const Rect bounds{0, 0, double(width), double(height)};
    const auto paint = [&] { surface.render([&](Canvas& canvas) { paintWithLayers(canvas, editor, bounds); }); };
    // Many editors build their control list while painting.
    editor.advanceFrame();
    paint();
    // One call: an editor may rebuild its list (and invalidate the span) on each call.
    const auto listed = editor.controls();
    const std::vector<ControlInfo> controls(listed.begin(), listed.end());
    auto audit = auditControls(controls, bounds, editor.focusedControl(), options);
    std::set<std::uint64_t> interactiveIds;
    for (const auto& c : controls) if (interactive(c) && c.enabled && c.identity) interactiveIds.insert(c.identity);
    if (options.keyboardSteps && !interactiveIds.empty()) {
        // Keyboard users move with Tab; every enabled control should be reachable.
        std::set<std::uint64_t> reached;
        for (unsigned step = 0; step < options.keyboardSteps && reached.size() < interactiveIds.size(); ++step) {
            editor.keyboard({9});
            editor.advanceFrame();
            paint();
            if (const auto id = editor.focusedControl(); interactiveIds.contains(id)) reached.insert(id);
        }
        if (reached.empty())
            audit.issues.push_back({Severity::error, "keyboard", "editor",
                                    "Tab never moved focus to a control; keyboard and screen-reader users cannot operate it"});
        else if (reached.size() < interactiveIds.size()) {
            for (const auto& c : controls)
                if (interactiveIds.contains(c.identity) && !reached.contains(c.identity))
                    audit.issues.push_back({Severity::warning, "keyboard", label(c), "is never reached by Tab"});
        }
        // Screen readers move focus themselves through the accessibility API.
        for (const auto& c : controls)
            if (interactiveIds.contains(c.identity) && !editor.accessibleAction(c.identity, AccessibleAction::focus, 0))
                audit.issues.push_back({Severity::warning, "accessible-focus", label(c), "refuses focus requested by a screen reader"});
    }
    std::ranges::stable_sort(audit.issues, [](const auto& a, const auto& b) { return a.severity < b.severity; });
    return audit;
}

AccessibilityAudit auditThemeContrast(const themes::Theme& theme) {
    using R = themes::Role;
    AccessibilityAudit audit;
    char text[160];
    const auto check = [&](R foreground, R background, double minimum, const char* rule, const char* use) {
        const double ratio = contrastRatio(theme.color(foreground), theme.color(background));
        if (ratio + 1e-9 >= minimum) return;
        std::snprintf(text, sizeof text, "%s on %s is %.2f:1; %s needs %.1f:1", std::string(themes::roleNames[unsigned(foreground)]).c_str(),
                      std::string(themes::roleNames[unsigned(background)]).c_str(), ratio, use, minimum);
        audit.issues.push_back({minimum >= 4.5 ? Severity::error : Severity::warning, rule, theme.name, text});
    };
    for (R surface : {R::background, R::panel, R::surface}) {
        check(R::ink, surface, 4.5, "text-contrast", "text (WCAG 1.4.3)");
        check(R::muted, surface, 4.5, "text-contrast", "secondary text (WCAG 1.4.3)");
    }
    for (R surface : {R::panel, R::surface}) check(R::accent, surface, 3.0, "control-contrast", "a value indicator (WCAG 1.4.11)");
    check(R::edge, R::background, 3.0, "control-contrast", "a control outline (WCAG 1.4.11)");
    return audit;
}

} // namespace cell::ui
