// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/plugin.hpp>

namespace cell {

// Call on one serialized control thread. MIDI device callbacks must dispatch
// controller edits to this thread. Host automation uses the normal audio path.
class ControlSession {
public:
    static constexpr std::size_t historyCapacity = 32;

    struct Endpoint {
        std::span<const Parameter> fields;
        std::function<double(ParamId)> read;
        std::function<bool(ParamId)> begin;
        std::function<bool(ParamId, double, bool)> write;
        std::function<bool(ParamId)> end;
        std::function<std::optional<ParameterPresentation>(ParamId)> presentation{};
    };
    using Allow = std::function<bool(ParamId)>;

    explicit ControlSession(Engine& engine) : ControlSession({
        engine.parameters().descriptors(),
        [&engine](ParamId id) { return engine.parameters().getAcquire(id); },
        [&engine](ParamId id) { return engine.beginEdits(std::span(&id, 1)); },
        [&engine](ParamId id, double value, bool active) {
            return active ? engine.editValues(std::array{std::pair{id, value}}) : engine.editGesture(id, value);
        },
        [&engine](ParamId id) { return engine.endEdits(std::span(&id, 1)); },
        [&engine](ParamId id) -> std::optional<ParameterPresentation> {
            const auto* source = dynamic_cast<const ParameterPresentationSource*>(&engine.processor());
            return source ? std::optional(resolveParameterPresentation(*engine.parameters().find(id), source))
                          : std::nullopt;
        }
    }) {}

    explicit ControlSession(Endpoint endpoint) : endpoint_(std::move(endpoint)) {
        if (!endpoint_.read || !endpoint_.begin || !endpoint_.write || !endpoint_.end)
            throw std::invalid_argument("Incomplete parameter control endpoint");
    }

    ~ControlSession() {
        for (const auto& edit : std::span(active_).first(activeCount_)) {
            try { endpoint_.end(edit.id); } catch (...) {}
        }
    }

    ControlSession(const ControlSession&) = delete;
    ControlSession& operator=(const ControlSession&) = delete;

    std::span<const Parameter> parameters() const noexcept { return endpoint_.fields; }

    struct View {
        ParameterPresentation presentation;
        double value;
    };

    std::optional<View> describe(ParamId id) const {
        const auto* storage = find(id);
        if (!storage) return {};
        auto override = presentation(id);
        auto presented = override ? std::move(*override) : ParameterPresentation{*storage};
        const auto current = mapParameterValue(endpoint_.read(id), *storage, presented.field);
        return View{std::move(presented), current};
    }

    std::optional<ParameterPresentation> presentation(ParamId id) const {
        return endpoint_.presentation && find(id) ? endpoint_.presentation(id) : std::nullopt;
    }

    bool begin(ParamId id) {
        if (activeCount_ == active_.size() || gesture(id) || !writable(id)) return false;
        const auto before = endpoint_.read(id);
        if (!endpoint_.begin(id)) return false;
        active_[activeCount_++] = {id, before, before};
        return true;
    }

    bool setPresented(ParamId id, double value) {
        const auto* field = find(id);
        if (!field || !std::isfinite(value)) return false;
        const auto view = presentation(id);
        if (view && (view->hidden || view->readOnly)) return false;
        return write(*field, mapParameterValue(value, view ? view->field : *field, *field));
    }

    bool setNormalized(ParamId id, double value) {
        const auto* storage = find(id);
        if (!storage || !std::isfinite(value) || value < 0 || value > 1) return false;
        const auto view = presentation(id);
        if (view && (view->hidden || view->readOnly)) return false;
        const auto& field = view ? view->field : *storage;
        return write(*storage, mapParameterValue(field.fromNormalized(value), field, *storage));
    }

    bool end(ParamId id) {
        auto* edit = gesture(id);
        if (!edit || !endpoint_.end(id)) return false;
        record(*edit);
        *edit = active_[--activeCount_];
        return true;
    }

    // The filter prevents a web client from undoing edits outside its allow-list.
    bool canUndo(const Allow& allowed = {}) const {
        return cursor_ && available(history_[cursor_ - 1], false, allowed);
    }
    bool canRedo(const Allow& allowed = {}) const {
        return cursor_ < count_ && available(history_[cursor_], true, allowed);
    }
    bool undo(const Allow& allowed = {}) {
        if (!canUndo(allowed)) return false;
        const auto& edit = history_[cursor_ - 1];
        if (!endpoint_.write(edit.id, edit.before, false)) return false;
        --cursor_;
        return true;
    }
    bool redo(const Allow& allowed = {}) {
        if (!canRedo(allowed)) return false;
        const auto& edit = history_[cursor_];
        if (!endpoint_.write(edit.id, edit.after, false)) return false;
        ++cursor_;
        return true;
    }
    bool hasActiveGestures() const noexcept { return activeCount_ != 0; }
    bool isEditing(ParamId id) const noexcept {
        const auto entries = std::span(active_).first(activeCount_);
        return std::ranges::find(entries, id, &Change::id) != entries.end();
    }
    void clearHistory() noexcept { count_ = cursor_ = 0; }

private:
    struct Change { ParamId id; double before, after; };

    const Parameter* find(ParamId id) const noexcept {
        const auto field = std::ranges::find(endpoint_.fields, id, &Parameter::id);
        return field != endpoint_.fields.end() ? &*field : nullptr;
    }
    bool writable(ParamId id) const {
        if (!find(id)) return false;
        const auto view = presentation(id);
        return !view || (!view->hidden && !view->readOnly);
    }
    Change* gesture(ParamId id) noexcept {
        const auto entries = std::span(active_).first(activeCount_);
        const auto found = std::ranges::find(entries, id, &Change::id);
        return found != entries.end() ? &*found : nullptr;
    }
    bool write(const Parameter& field, double value) {
        auto* edit = gesture(field.id);
        const auto before = edit ? edit->before : endpoint_.read(field.id);
        value = field.clamp(value);
        if (!endpoint_.write(field.id, value, edit != nullptr)) return false;
        if (edit) edit->after = value;
        else record({field.id, before, value});
        return true;
    }
    bool available(const Change& edit, bool redo, const Allow& allowed) const {
        return !activeCount_ && (!allowed || allowed(edit.id)) && writable(edit.id) &&
            endpoint_.read(edit.id) == (redo ? edit.before : edit.after);
    }
    void record(Change edit) noexcept {
        if (edit.before == edit.after) return;
        if (cursor_ == history_.size()) {
            std::move(history_.begin() + 1, history_.end(), history_.begin());
            --cursor_;
        }
        history_[cursor_++] = edit;
        count_ = cursor_;
    }

    Endpoint endpoint_;
    std::array<Change, Engine::maxConcurrentGestures> active_{};
    std::array<Change, historyCapacity> history_{};
    std::size_t activeCount_{}, cursor_{}, count_{};
};

} // namespace cell
