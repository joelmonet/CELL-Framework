// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/audio.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cell {

// Prepare on the control thread. Published timelines are immutable and all
// queries are allocation-free. Sample zero is quarter note zero.
class MusicalTimeline {
public:
    struct Tempo {
        std::uint64_t sample;
        double bpm;
        bool rampToNext{};
    };
    struct Meter {
        std::uint64_t sample, bar;
        unsigned numerator, denominator;
        std::vector<unsigned> groups{};
        unsigned pickupUnits{};
    };
    struct Key {
        std::uint64_t sample;
        unsigned tonic;
        std::uint16_t scale; // Twelve pitch classes relative to the tonic.
    };
    struct MeterPosition {
        std::uint64_t bar;
        double unitInBar; // Zero-based, measured in units of the denominator.
        unsigned accentGroup;
    };

    MusicalTimeline(unsigned sampleRate, std::vector<Tempo>, std::vector<Meter> = {},
                    std::vector<Key> = {});
    static MusicalTimeline parse(unsigned sampleRate, std::string_view json);
    std::string serialize() const;
    unsigned sampleRate() const noexcept { return rate_; }

    std::span<const Tempo> tempos() const noexcept { return tempos_; }
    std::span<const Meter> meters() const noexcept { return meters_; }
    std::span<const Key> keys() const noexcept { return keys_; }
    double bpmAt(std::uint64_t sample) const noexcept;
    double quarterAt(std::uint64_t sample) const noexcept;
    std::optional<std::uint64_t> sampleAtQuarter(double quarter) const noexcept;
    const Meter* meterAt(std::uint64_t sample) const noexcept;
    std::optional<MeterPosition> meterPositionAt(std::uint64_t sample) const noexcept;
    const Key* keyAt(std::uint64_t sample) const noexcept;
    // Use a new snapshot at each authored change and after a seek or wrap.
    Transport transportAt(std::uint64_t sample, bool playing) const noexcept;
    std::optional<std::uint64_t> nextChangeAfter(std::uint64_t sample) const noexcept;

private:
    struct TempoIndex {
        long double quarter, slope;
    };
    std::size_t tempoIndex(std::uint64_t sample) const noexcept;
    long double preciseQuarterAt(std::uint64_t sample) const noexcept;

    unsigned rate_;
    std::vector<Tempo> tempos_;
    std::vector<Meter> meters_;
    std::vector<Key> keys_;
    std::vector<TempoIndex> index_;
};

} // namespace cell
