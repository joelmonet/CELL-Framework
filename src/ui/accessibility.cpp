// Original Cell Framework implementation; see LICENSE.
#include "accessibility.hpp"
#include <cell/text.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cctype>
#include <charconv>
#include <cmath>
#include <unordered_set>

namespace cell::ui {
void Editor::announce(std::string_view text, Politeness politeness) {
    // Plain text only: drop control characters, trim, cap at 500 bytes.
    std::string clean;
    for (const unsigned char ch : text) {
        if (clean.size() >= 500) break;
        clean += ch < 32 || ch == 127 ? ' ' : char(ch);
    }
    const auto first = clean.find_first_not_of(' ');
    if (first == std::string::npos) return;
    clean = clean.substr(first, clean.find_last_not_of(' ') - first + 1);
    if (clean.size() >= 500) {  // never end inside a UTF-8 sequence
        auto lead = clean.size() - 1;
        while (lead > 0 && (static_cast<unsigned char>(clean[lead]) & 0xc0) == 0x80) --lead;
        const auto byte = static_cast<unsigned char>(clean[lead]);
        const std::size_t length = byte >= 0xf0 ? 4 : byte >= 0xe0 ? 3 : byte >= 0xc0 ? 2 : 1;
        if (clean.size() - lead < length) clean.resize(lead);
    }
    const auto now = std::uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    if (clean == lastAnnouncement_ && now - lastAnnouncementTime_ < 500) return;
    lastAnnouncement_ = clean;
    lastAnnouncementTime_ = now;
    if (announcements_.size() >= 8) announcements_.erase(announcements_.begin());
    announcements_.push_back({std::move(clean), politeness});
}
} // namespace cell::ui

namespace cell::ui::detail {
namespace {
std::string_view trim(std::string_view text) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}
bool sameText(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}
bool endsWith(std::string_view text, std::string_view suffix) noexcept {
    return suffix.size() <= text.size() && sameText(text.substr(text.size() - suffix.size()), suffix);
}
std::string number(double value) {
    char text[64];
    // Shortest round-trip form: "0.5", "440", "-6.25".
    const auto converted = std::to_chars(text, text + sizeof(text), value);
    return converted.ec == std::errc{} ? std::string(text, converted.ptr) : std::string();
}
std::uint64_t mix(std::uint64_t value) noexcept {
    // SplitMix64 finalizer: spreads derived identities across the range.
    value += 0x9e3779b97f4a7c15ull;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}
} // namespace

const char* accessibleRoleName(ControlInfo::Role role) noexcept {
    switch (role) {
    case ControlInfo::Role::slider: return "Slider";
    case ControlInfo::Role::textbox: return "Text field";
    case ControlInfo::Role::button: return "Button";
    case ControlInfo::Role::choice: return "Choice";
    case ControlInfo::Role::group: return "Group";
    }
    return "Control";
}

std::string accessibleValueText(const ControlInfo& control) {
    if (!control.valueText.empty()) {
        if (control.unit.empty() || endsWith(control.valueText, control.unit)) return control.valueText;
        return control.valueText + " " + control.unit;
    }
    if (!control.hasValue || !std::isfinite(control.value)) return {};
    if (control.role == ControlInfo::Role::button || control.role == ControlInfo::Role::choice) return {};
    auto text = number(control.value);
    if (!control.unit.empty()) text += " " + control.unit;
    return text;
}

std::vector<AccessibleNode> accessibleNodes(std::span<const ControlInfo> controls) {
    std::vector<AccessibleNode> nodes;
    nodes.reserve(controls.size());
    std::unordered_set<std::uint64_t> used;
    used.reserve(controls.size() * 2);
    for (std::size_t index = 0; index < controls.size(); ++index) {
        const auto& control = controls[index];
        AccessibleNode node;
        node.identity = control.identity;
        if (!node.identity || used.contains(node.identity)) {
            // Derived from what identifies the control in this layout, not
            // from a counter, so it survives refreshes while the layout holds.
            std::uint64_t seed = mix((std::uint64_t(control.id) << 8) ^ std::uint64_t(control.role));
            seed = mix(seed ^ std::uint64_t(index));
            while (!seed || used.contains(seed)) seed = mix(seed + 1);
            node.identity = seed;
        }
        used.insert(node.identity);
        node.role = control.role;
        node.name = !control.accessibleName.empty() ? control.accessibleName : !control.label.empty() ? control.label : accessibleRoleName(control.role);
        node.value = accessibleValueText(control);
        node.unit = control.unit;
        node.bounds = control.bounds;
        node.enabled = control.enabled;
        const bool ranged = control.role == ControlInfo::Role::slider || control.role == ControlInfo::Role::textbox;
        node.hasRange = ranged && control.hasValue && std::isfinite(control.minimum) && std::isfinite(control.maximum) && control.maximum > control.minimum;
        if (control.hasValue && std::isfinite(control.value)) node.current = control.value;
        if (node.hasRange) {
            node.minimum = control.minimum;
            node.maximum = control.maximum;
        }
        node.checkable = !ranged && control.role != ControlInfo::Role::group && control.hasValue;
        node.checked = node.checkable && control.value != 0;
        nodes.push_back(std::move(node));
    }
    return nodes;
}

const AccessibleNode* AccessibleSnapshot::find(std::uint64_t identity) const noexcept {
    const auto index = indexOf(identity);
    return index < 0 ? nullptr : &nodes[std::size_t(index)];
}

std::ptrdiff_t AccessibleSnapshot::indexOf(std::uint64_t identity) const noexcept {
    if (!identity) return -1;
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].identity == identity) return std::ptrdiff_t(i);
    return -1;
}

const AccessibleNode* AccessibleSnapshot::hitTest(Point logical) const noexcept {
    const AccessibleNode* group = nullptr;
    for (auto node = nodes.rbegin(); node != nodes.rend(); ++node) {
        if (!node->bounds.contains(logical)) continue;
        if (node->role != ControlInfo::Role::group) return &*node;
        if (!group) group = &*node;
    }
    return group;
}

std::optional<double> parseAccessibleValue(const AccessibleNode& node, std::string_view text) {
    text = trim(text);
    if (text.empty()) return std::nullopt;
    if (text.front() == '+') text.remove_prefix(1);
    // Accept the typographic minus that Cell's own value text uses.
    std::string normalized;
    if (text.starts_with("\xE2\x88\x92")) { normalized = "-"; normalized += text.substr(3); text = normalized; }
    double value{};
    const auto converted = cell::detail::parseDoubleChars(text.data(), text.data() + text.size(), value);
    if (converted.ec != std::errc{} || !std::isfinite(value)) return std::nullopt;
    const auto suffix = trim(text.substr(std::size_t(converted.ptr - text.data())));
    if (!suffix.empty() && (node.unit.empty() || !sameText(suffix, node.unit))) return std::nullopt;
    if (node.hasRange && (value < node.minimum || value > node.maximum)) return std::nullopt;
    return value;
}

std::vector<AccessibilityEvent> AccessibilityModel::refresh(const Editor& editor, double contentScale) {
    auto next = std::make_shared<AccessibleSnapshot>();
    next->nodes = accessibleNodes(editor.controls());
    next->title = editor.title();
    const auto size = editor.preferredSize();
    next->bounds = {0, 0, size.x, size.y};
    next->contentScale = contentScale > 0 ? contentScale : 1;
    const auto focused = editor.focusedControl();
    next->focused = next->find(focused) ? focused : 0;
    for (auto& node : next->nodes) node.focused = node.identity == next->focused;

    std::vector<AccessibilityEvent> events;
    std::shared_ptr<const AccessibleSnapshot> previous;
    {
        std::lock_guard lock(mutex_);
        previous = snapshot_;
    }
    if (!previous) {
        next->generation = ++generation_;
        events.push_back({AccessibilityChange::structure, 0});
        if (next->focused) events.push_back({AccessibilityChange::focus, next->focused});
    } else {
        bool structure = previous->nodes.size() != next->nodes.size();
        for (std::size_t i = 0; !structure && i < next->nodes.size(); ++i)
            structure = previous->nodes[i].identity != next->nodes[i].identity;
        next->generation = structure ? ++generation_ : previous->generation;
        if (structure) events.push_back({AccessibilityChange::structure, 0});
        for (const auto& node : next->nodes) {
            const auto* old = previous->find(node.identity);
            if (!old) continue;
            if (old->name != node.name) events.push_back({AccessibilityChange::name, node.identity});
            if (old->value != node.value || old->current != node.current || old->checked != node.checked) events.push_back({AccessibilityChange::value, node.identity});
            if (old->enabled != node.enabled || old->hasRange != node.hasRange || old->minimum != node.minimum || old->maximum != node.maximum)
                events.push_back({AccessibilityChange::state, node.identity});
            if (old->bounds.x != node.bounds.x || old->bounds.y != node.bounds.y || old->bounds.width != node.bounds.width || old->bounds.height != node.bounds.height)
                events.push_back({AccessibilityChange::bounds, node.identity});
        }
        if (previous->focused != next->focused) events.push_back({AccessibilityChange::focus, next->focused});
        if (previous->title != next->title) events.push_back({AccessibilityChange::name, 0});
        if (events.empty() && previous->contentScale == next->contentScale && previous->bounds.width == next->bounds.width &&
            previous->bounds.height == next->bounds.height)
            return events;  // unchanged: keep the published snapshot
    }
    std::lock_guard lock(mutex_);
    snapshot_ = std::move(next);
    return events;
}

std::shared_ptr<const AccessibleSnapshot> AccessibilityModel::snapshot() const {
    std::lock_guard lock(mutex_);
    return snapshot_;
}

void AccessibilityModel::request(std::uint64_t identity, AccessibleAction action, double value) {
    std::lock_guard lock(mutex_);
    // Bounded: a stuck GUI thread must not let a screen reader grow memory.
    if (pending_.size() >= 64) pending_.erase(pending_.begin());
    pending_.push_back({identity, action, value});
}

bool AccessibilityModel::drain(Editor& editor) {
    std::vector<Request> requests;
    {
        std::lock_guard lock(mutex_);
        requests.swap(pending_);
    }
    bool handled = false;
    for (const auto& request : requests) handled = perform(editor, request.identity, request.action, request.value) || handled;
    return handled;
}

bool AccessibilityModel::perform(Editor& editor, std::uint64_t identity, AccessibleAction action, double value) {
    const auto current = snapshot();
    const auto* node = current ? current->find(identity) : nullptr;
    if (!node) return false;
    if (!node->enabled && action != AccessibleAction::focus) return false;
    if (action == AccessibleAction::setValue && (!std::isfinite(value) || (node->hasRange && (value < node->minimum || value > node->maximum))))
        return false;
    const bool handled = editor.accessibleAction(identity, action, value);
    if (handled && editor.invalidate) editor.invalidate();
    return handled;
}

void AccessibilityModel::reset() {
    std::lock_guard lock(mutex_);
    snapshot_.reset();
    pending_.clear();
}

bool systemAccessibilityOverride(SystemAccessibility& settings) {
    const char* value = std::getenv("CELL_SYSTEM_ACCESSIBILITY");
    if (!value) return false;
    settings = {};
    std::string_view list(value);
    while (!list.empty()) {
        const auto comma = list.find(',');
        const auto item = trim(list.substr(0, comma));
        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
        if (item == "high-contrast") settings.highContrast = true;
        else if (item == "reduce-motion") settings.reduceMotion = true;
        else if (item == "reduce-transparency") settings.reduceTransparency = true;
        else if (item == "dark") settings.darkMode = true;
        else if (item.starts_with("text-scale=")) {
            double scale{};
            const auto text = item.substr(11);
            if (cell::detail::parseDoubleChars(text.data(), text.data() + text.size(), scale).ec == std::errc{} && scale >= 0.5 && scale <= 4)
                settings.textScale = scale;
        }
    }
    return true;
}

} // namespace cell::ui::detail
