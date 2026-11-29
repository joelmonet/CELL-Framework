// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/control_session.hpp>
#include <cell/midi.hpp>

namespace cell::midi {

// A single hardware binding. Use on the ControlSession's serialized thread.
// Use it with normalized values, encoder ticks or an addressed MIDI CC.
class ParameterController {
public:
    enum class Mode { absolute, pickup, relative };
    enum class Result { applied, unchanged, waitingForPickup, unavailable, busy, invalid };
    enum class EncoderEncoding { twosComplement, binaryOffset, signMagnitude };
    struct ControlChange {
        std::uint8_t channel, number;
        std::uint8_t group{}; // MIDI 1 byte messages use group zero.
        EncoderEncoding encoding = EncoderEncoding::twosComplement;
    };
    struct Mapping {
        Mode mode = Mode::absolute;
        double minimum = 0, maximum = 1; // Normalized parameter bounds.
        double step = .01;              // Normalized distance per continuous encoder tick.
        double pickupDistance = .5 / 127;
    };

    ParameterController(ControlSession& controls, ParamId id, Mapping mapping)
        : controls_(controls), id_(id), mapping_(mapping) {
        if ((mapping.mode != Mode::absolute && mapping.mode != Mode::pickup && mapping.mode != Mode::relative) ||
            !unit(mapping.minimum) || !unit(mapping.maximum) || mapping.minimum >= mapping.maximum ||
            !unit(mapping.step) || mapping.step == 0 || !unit(mapping.pickupDistance))
            throw std::invalid_argument("Invalid hardware parameter mapping");
    }

    ~ParameterController() {
        try { (void)endTouch(); } catch (...) {}
    }
    ParameterController(const ParameterController&) = delete;
    ParameterController& operator=(const ParameterController&) = delete;

    // First accepted movement starts the host gesture. Waiting for pickup
    // leaves the parameter available to other editors.
    void beginTouch() noexcept { touching_ = true; }

    bool endTouch() {
        if (ownsGesture_ && !controls_.end(id_)) return false;
        ownsGesture_ = touching_ = false;
        return true;
    }

    // Use when disconnecting, remapping or recalling a preset with the same value.
    bool reset() {
        if (!endTouch()) return false;
        disarmPickup();
        observation_.reset();
        lastFeedback_.reset();
        return true;
    }

    // Absolute/pickup expects [0,1]. Relative expects signed integer ticks
    // in [-127,127], decoded by the device adapter.
    Result move(double input) {
        const bool relative = mapping_.mode == Mode::relative;
        if (relative ? (!std::isfinite(input) || std::abs(input) > 127 || std::trunc(input) != input) : !unit(input))
            return Result::invalid;
        const auto view = controls_.describe(id_);
        if (!synchronize(view)) return Result::busy;
        if (!view || view->presentation.hidden || view->presentation.readOnly) return Result::unavailable;
        if (!ownsGesture_ && controls_.isEditing(id_)) return Result::busy;

        const auto& field = view->presentation.field;
        const auto current = observation_->position;
        double target;
        if (relative) {
            if (input == 0) return Result::unchanged;
            target = field.step > 0 ? field.toNormalized(field.clamp(view->value + input * field.step))
                                    : current + input * mapping_.step;
        } else {
            target = std::lerp(mapping_.minimum, mapping_.maximum, input);
            if (mapping_.mode == Mode::pickup && !latched_) {
                const auto pickup = std::clamp(current, mapping_.minimum, mapping_.maximum);
                const bool crossed = previous_ && pickup >= std::min(*previous_, target) &&
                                     pickup <= std::max(*previous_, target);
                if (!crossed && std::abs(target - pickup) > mapping_.pickupDistance) {
                    previous_ = target;
                    return Result::waitingForPickup;
                }
            }
        }
        target = std::clamp(target, mapping_.minimum, mapping_.maximum);
        if (field.fromNormalized(target) == field.clamp(view->value)) {
            latched_ = true;
            return Result::unchanged;
        }
        if (touching_ && !ownsGesture_) {
            if (!controls_.begin(id_)) return Result::busy;
            ownsGesture_ = true;
        }
        if (!controls_.setNormalized(id_, target)) return Result::busy;
        observation_ = observe(controls_.describe(id_));
        latched_ = true;
        return Result::applied;
    }

    // A nonmatching message returns an empty result. MIDI 2 Channel Voice
    // CC retains its 32-bit absolute value. Relative CC encodings use 7 bits.
    std::optional<Result> receiveCc(const MidiEvent& event, ControlChange address) {
        if (address.channel > 15 || address.number >= 120 || address.group > 15) return Result::invalid;
        const unsigned status = 0xb0u | address.channel;
        unsigned value;
        if (event.isUmp()) {
            if (!validUmp(event)) return {};
            const auto word = event.ump[0];
            if (((word >> 24) & 15) != address.group || ((word >> 16) & 255) != status ||
                ((word >> 8) & 255) != address.number) return {};
            if (word >> 28 == 4) {
                if ((word & 255) || mapping_.mode == Mode::relative) return Result::invalid;
                return move(event.ump[1] / 4294967295.0);
            }
            if (word >> 28 != 2) return {};
            value = word & 255;
        } else {
            if (event.isSysEx() || address.group || event.size != 3 || event.data[0] != status ||
                event.data[1] != address.number) return {};
            value = event.data[2];
        }
        if (value > 127) return Result::invalid;
        if (mapping_.mode != Mode::relative) return move(value / 127.0);
        switch (address.encoding) {
        case EncoderEncoding::twosComplement: return move(value < 64 ? int(value) : int(value) - 128);
        case EncoderEncoding::binaryOffset: return move(int(value) - 64);
        case EncoderEncoding::signMagnitude: return move(value < 64 ? int(value) : 64 - int(value));
        }
        return Result::invalid;
    }

    // Return a full MIDI CC feedback value once, then only on changes.
    // Send it through the device's output route without feeding it into move().
    std::optional<std::uint8_t> takeFeedback() {
        const auto view = controls_.describe(id_);
        if (!synchronize(view) || !observation_) return {};
        const auto position = (observation_->position - mapping_.minimum) / (mapping_.maximum - mapping_.minimum);
        const auto value = static_cast<std::uint8_t>(std::lround(127 * std::clamp(position, 0., 1.)));
        if (lastFeedback_ == value) return {};
        lastFeedback_ = value;
        return value;
    }

private:
    struct Observation {
        double position, minimum, maximum, step, skew;
        bool operator==(const Observation&) const = default;
    };

    static bool unit(double value) noexcept { return value >= 0 && value <= 1; }

    static std::optional<Observation> observe(const std::optional<ControlSession::View>& view) {
        if (!view || view->presentation.hidden || view->presentation.readOnly) return {};
        const auto& field = view->presentation.field;
        return Observation{field.toNormalized(view->value), field.minimum, field.maximum, field.step, field.skew};
    }

    bool synchronize(const std::optional<ControlSession::View>& view) {
        const auto next = observe(view);
        if (next != observation_) {
            if (ownsGesture_) {
                if (!controls_.end(id_)) return false;
                ownsGesture_ = false;
            }
            disarmPickup();
            observation_ = next;
            if (!next) lastFeedback_.reset();
        }
        return true;
    }

    void disarmPickup() noexcept {
        previous_.reset();
        latched_ = false;
    }

    ControlSession& controls_;
    ParamId id_;
    Mapping mapping_;
    std::optional<Observation> observation_;
    std::optional<double> previous_;
    std::optional<std::uint8_t> lastFeedback_;
    bool latched_{}, touching_{}, ownsGesture_{};
};

} // namespace cell::midi
