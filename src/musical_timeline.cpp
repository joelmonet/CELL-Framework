// Original Cell Framework implementation; see LICENSE.
#include <cell/musical_timeline.hpp>
#include <cell/json.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace cell {
namespace {

void require(bool valid, const char* message) {
    if (!valid) throw std::invalid_argument(message);
}

template<class Point>
void checkOrder(const std::vector<Point>& points) {
    require(points.size() <= 1024, "Too many musical timeline points");
    for (std::size_t i = 1; i < points.size(); ++i)
        require(points[i].sample > points[i - 1].sample, "Musical timeline points must advance in sample order");
}

template<class Point>
auto after(const std::vector<Point>& points, std::uint64_t sample) noexcept {
    return std::upper_bound(points.begin(), points.end(), sample,
        [](auto frame, const auto& point) { return frame < point.sample; });
}

template<class Point>
const Point* at(const std::vector<Point>& points, std::uint64_t sample) noexcept {
    const auto found = after(points, sample);
    return found == points.begin() ? nullptr : &*std::prev(found);
}

using json::Value;

void fields(const Value& value, std::initializer_list<std::string_view> required,
            std::initializer_list<std::string_view> optional = {}) {
    const auto* object = value.object();
    require(object, "Expected a musical timeline object");
    const auto present = std::count_if(optional.begin(), optional.end(),
                                       [&](auto key) { return object->contains(key); });
    require(object->size() == required.size() + present, "Unexpected musical timeline fields");
    for (auto key : required) require(object->contains(key), "Missing musical timeline field");
}

const Value::Array& points(const Value& value) {
    const auto* array = value.array();
    require(array && array->size() <= 1024, "Invalid musical timeline point list");
    return *array;
}

std::uint64_t integer(const Value& value, std::uint64_t max = UINT64_MAX) {
    const auto* number = value.unsignedInteger();
    require(number && *number <= max, "Invalid musical timeline integer");
    return *number;
}

} // namespace

MusicalTimeline::MusicalTimeline(unsigned sampleRate, std::vector<Tempo> tempos,
                                 std::vector<Meter> meters, std::vector<Key> keys)
    : rate_(sampleRate), tempos_(std::move(tempos)), meters_(std::move(meters)), keys_(std::move(keys)) {
    require(rate_ >= 8000 && rate_ <= 384000, "Unsupported musical timeline sample rate");
    checkOrder(tempos_);
    checkOrder(meters_);
    checkOrder(keys_);
    require(!tempos_.empty() && tempos_.front().sample == 0 && !tempos_.back().rampToNext,
            "Tempo lane must start at zero and end with a held tempo");
    for (const auto& tempo : tempos_)
        require(std::isfinite(tempo.bpm) && tempo.bpm >= 1 && tempo.bpm <= 1000, "Tempo outside [1, 1000] BPM");
    for (const auto& meter : meters_) {
        require(meter.numerator >= 1 && meter.numerator <= 64 && meter.denominator <= 64 &&
                std::has_single_bit(meter.denominator) && meter.pickupUnits < meter.numerator &&
                meter.bar <= (std::uint64_t{1} << 48), "Invalid meter or pickup");
        require(meter.groups.size() <= meter.numerator &&
                std::all_of(meter.groups.begin(), meter.groups.end(),
                            [&](auto size) { return size > 0 && size <= meter.numerator; }) &&
                (meter.groups.empty() || std::accumulate(meter.groups.begin(), meter.groups.end(), 0u) == meter.numerator),
                "Accent groups must add up to the meter numerator");
    }
    for (const auto& key : keys_)
        require(key.tonic < 12 && key.scale <= 0xfff && (key.scale & 1), "Invalid tonic or scale");
    index_.reserve(tempos_.size());
    long double quarter{};
    for (std::size_t i = 0; i < tempos_.size(); ++i) {
        const auto& current = tempos_[i];
        const bool hasNext = i + 1 < tempos_.size();
        const auto next = hasNext ? tempos_[i + 1] : current;
        const auto length = static_cast<long double>(next.sample - current.sample);
        const auto end = current.rampToNext ? next.bpm : current.bpm;
        index_.push_back({quarter, current.rampToNext ? (end - current.bpm) / length : 0});
        quarter += length * (static_cast<long double>(current.bpm) + end) / (120.L * rate_);
    }
}

MusicalTimeline MusicalTimeline::parse(unsigned rate, std::string_view text) {
    const auto root = json::read(text);
    fields(root, {"schema", "tempo"}, {"meter", "key"});
    require(root["schema"].text() == "cell.musical-timeline.v1", "Unsupported musical timeline schema");
    std::vector<Tempo> tempo;
    std::vector<Meter> meter;
    std::vector<Key> key;
    for (const auto& point : points(root["tempo"])) {
        fields(point, {"sample", "bpm"}, {"curve"});
        const auto curve = point["curve"].text();
        require(!point.object()->contains("curve") || curve == "hold" || curve == "linear", "Unknown tempo curve");
        const auto* bpm = point["bpm"].number();
        require(bpm, "Expected BPM in tempo lane");
        tempo.push_back({integer(point["sample"]), *bpm, curve == "linear"});
    }
    if (root.object()->contains("meter")) {
        for (const auto& point : points(root["meter"])) {
            fields(point, {"sample", "bar", "numerator", "denominator"}, {"groups", "pickupUnits"});
            Meter value{integer(point["sample"]), integer(point["bar"]),
                        static_cast<unsigned>(integer(point["numerator"], 64)),
                        static_cast<unsigned>(integer(point["denominator"], 64))};
            if (point.object()->contains("groups"))
                for (const auto& group : points(point["groups"]))
                    value.groups.push_back(static_cast<unsigned>(integer(group, 64)));
            if (point.object()->contains("pickupUnits"))
                value.pickupUnits = static_cast<unsigned>(integer(point["pickupUnits"], 63));
            meter.push_back(std::move(value));
        }
    }
    if (root.object()->contains("key")) {
        for (const auto& point : points(root["key"])) {
            fields(point, {"sample", "tonic", "scale"});
            key.push_back({integer(point["sample"]), static_cast<unsigned>(integer(point["tonic"], 11)),
                           static_cast<std::uint16_t>(integer(point["scale"], 0xfff))});
        }
    }
    return MusicalTimeline(rate, std::move(tempo), std::move(meter), std::move(key));
}

std::string MusicalTimeline::serialize() const {
    Value::Array tempo, meter, key;
    for (const auto& point : tempos_)
        tempo.emplace_back(Value::Object{{"sample", Value(point.sample)}, {"bpm", Value(point.bpm)},
                          {"curve", Value(point.rampToNext ? "linear" : "hold")}});
    for (const auto& point : meters_) {
        Value::Array groups;
        for (auto size : point.groups) groups.emplace_back(size);
        meter.emplace_back(Value::Object{{"sample", Value(point.sample)}, {"bar", Value(point.bar)},
                          {"numerator", Value(point.numerator)}, {"denominator", Value(point.denominator)},
                          {"pickupUnits", Value(point.pickupUnits)}, {"groups", Value(std::move(groups))}});
    }
    for (const auto& point : keys_)
        key.emplace_back(Value::Object{{"sample", Value(point.sample)}, {"tonic", Value(point.tonic)},
                         {"scale", Value(point.scale)}});
    return json::write(Value(Value::Object{{"schema", Value("cell.musical-timeline.v1")},
        {"tempo", Value(std::move(tempo))}, {"meter", Value(std::move(meter))}, {"key", Value(std::move(key))}}));
}

std::size_t MusicalTimeline::tempoIndex(std::uint64_t sample) const noexcept {
    return static_cast<std::size_t>(at(tempos_, sample) - tempos_.data());
}

double MusicalTimeline::bpmAt(std::uint64_t sample) const noexcept {
    const auto i = tempoIndex(sample);
    return static_cast<double>(tempos_[i].bpm + index_[i].slope * (sample - tempos_[i].sample));
}

long double MusicalTimeline::preciseQuarterAt(std::uint64_t sample) const noexcept {
    const auto i = tempoIndex(sample);
    const auto offset = static_cast<long double>(sample - tempos_[i].sample);
    return index_[i].quarter + offset * (tempos_[i].bpm + index_[i].slope * offset / 2) / (60.L * rate_);
}

double MusicalTimeline::quarterAt(std::uint64_t sample) const noexcept {
    return static_cast<double>(preciseQuarterAt(sample));
}

std::optional<std::uint64_t> MusicalTimeline::sampleAtQuarter(double quarter) const noexcept {
    if (!std::isfinite(quarter) || quarter < 0) return {};
    const auto end = std::upper_bound(index_.begin(), index_.end(), quarter,
        [](double value, const TempoIndex& point) { return value < point.quarter; });
    const auto i = static_cast<std::size_t>(std::prev(end) - index_.begin());
    const auto scaled = (quarter - index_[i].quarter) * (60.L * rate_);
    const auto bpm = static_cast<long double>(tempos_[i].bpm);
    const auto discriminant = bpm * bpm + 2 * index_[i].slope * scaled;
    if (discriminant < 0) return {};
    const auto sample = std::round(tempos_[i].sample + 2 * scaled / (bpm + std::sqrt(discriminant)));
    if (!std::isfinite(sample) || sample >= std::ldexp(1.L, 64)) return {};
    return static_cast<std::uint64_t>(sample);
}

const MusicalTimeline::Meter* MusicalTimeline::meterAt(std::uint64_t sample) const noexcept {
    return at(meters_, sample);
}

std::optional<MusicalTimeline::MeterPosition> MusicalTimeline::meterPositionAt(std::uint64_t sample) const noexcept {
    const auto* meter = meterAt(sample);
    if (!meter) return {};
    auto units = (preciseQuarterAt(sample) - preciseQuarterAt(meter->sample)) * meter->denominator / 4;
    units += meter->pickupUnits ? meter->numerator - meter->pickupUnits : 0;
    // Stabilize exact bar/group boundaries against floating-point evaluation.
    const auto nearest = std::round(units);
    if (std::abs(nearest - units) < 1e-9L) units = nearest;
    const auto completed = static_cast<std::uint64_t>(std::floor(units / meter->numerator));
    const auto position = units - static_cast<long double>(completed) * meter->numerator;
    unsigned group{}, next{};
    for (auto width : meter->groups) {
        next += width;
        if (position < next) break;
        ++group;
    }
    return MeterPosition{meter->bar + completed, static_cast<double>(position), group};
}

const MusicalTimeline::Key* MusicalTimeline::keyAt(std::uint64_t sample) const noexcept {
    return at(keys_, sample);
}

Transport MusicalTimeline::transportAt(std::uint64_t sample, bool playing) const noexcept {
    Transport transport;
    transport.playing = playing;
    transport.samplePositionValid = std::in_range<std::int64_t>(sample);
    transport.samplePosition = static_cast<std::int64_t>(
        std::min(sample, std::uint64_t{std::numeric_limits<std::int64_t>::max()}));
    transport.tempo = bpmAt(sample);
    transport.tempoIncrement = static_cast<double>(index_[tempoIndex(sample)].slope);
    transport.beatPosition = quarterAt(sample);
    transport.beatPositionValid = true;
    if (const auto* meter = meterAt(sample)) {
        transport.numerator = static_cast<std::uint16_t>(meter->numerator);
        transport.denominator = static_cast<std::uint16_t>(meter->denominator);
        transport.timeSignatureValid = true;
        const auto position = *meterPositionAt(sample);
        transport.barStartBeat = transport.beatPosition - position.unitInBar * 4 / meter->denominator;
        transport.barNumber = static_cast<std::int64_t>(position.bar);
        transport.barPositionValid = true;
    }
    if (const auto* key = keyAt(sample)) transport.key = Transport::Key{key->tonic, key->scale};
    return transport;
}

std::optional<std::uint64_t> MusicalTimeline::nextChangeAfter(std::uint64_t sample) const noexcept {
    std::optional<std::uint64_t> next;
    const auto visit = [&](const auto& lane) {
        const auto point = after(lane, sample);
        if (point != lane.end() && (!next || point->sample < *next)) next = point->sample;
    };
    visit(tempos_);
    visit(meters_);
    visit(keys_);
    return next;
}

} // namespace cell
