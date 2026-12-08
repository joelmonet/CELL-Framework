// Original Cell Framework implementation; see LICENSE.
#include "clap_trace.hpp"
#include <cell/dynamic_library.hpp>
#include <cell/files.hpp>
#include <clap/ext/audio-ports-config.h>
#include <clap/ext/preset-load.h>
#include <clap/ext/thread-check.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <utility>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>
#include <random>
#include <sstream>
#include <variant>
#include <vector>

namespace {
using namespace cell::clap_trace;
using Clock = std::chrono::steady_clock;
using Nanoseconds = std::chrono::duration<double, std::nano>;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

bool flag(Reader& in) {
    const auto value = in.get<std::uint8_t>();
    require(value <= 1, "Invalid flag in CLAP trace");
    return value != 0;
}

using Event = std::variant<clap_event_param_value_t, clap_event_param_mod_t, clap_event_param_gesture_t,
                           clap_event_midi_t, clap_event_midi2_t, clap_event_midi_sysex_t,
                           clap_event_note_t, clap_event_note_expression_t, clap_event_transport_t>;

class InputEvents {
public:
    void decode(Reader& in, std::uint32_t frames) {
        const auto count = in.get<std::uint32_t>();
        require(count <= maxEvents, "Too many events in CLAP trace");
        items_.clear();
        items_.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            clap_event_header_t head{};
            head.space_id = CLAP_CORE_EVENT_SPACE_ID;
            in(head.type, head.time, head.flags);
            require(head.time <= frames, "Event offset exceeds its block");
            switch (head.type) {
            case CLAP_EVENT_PARAM_VALUE:
                parameterFields(in, append<clap_event_param_value_t>(head)); break;
            case CLAP_EVENT_PARAM_MOD:
                parameterFields(in, append<clap_event_param_mod_t>(head)); break;
            case CLAP_EVENT_PARAM_GESTURE_BEGIN: case CLAP_EVENT_PARAM_GESTURE_END:
                in(append<clap_event_param_gesture_t>(head).param_id); break;
            case CLAP_EVENT_MIDI: {
                auto& event = append<clap_event_midi_t>(head);
                in(event.port_index, event.data);
                break;
            }
            case CLAP_EVENT_MIDI2: {
                auto& event = append<clap_event_midi2_t>(head);
                in(event.port_index, event.data);
                break;
            }
            case CLAP_EVENT_MIDI_SYSEX: {
                auto& event = append<clap_event_midi_sysex_t>(head);
                in(event.port_index);
                const auto bytes = in.blob();
                event.buffer = reinterpret_cast<const std::uint8_t*>(bytes.data());
                event.size = static_cast<std::uint32_t>(bytes.size());
                break;
            }
            case CLAP_EVENT_NOTE_ON: case CLAP_EVENT_NOTE_OFF: case CLAP_EVENT_NOTE_CHOKE: case CLAP_EVENT_NOTE_END: {
                auto& event = append<clap_event_note_t>(head);
                noteFields(in, event); in(event.velocity);
                break;
            }
            case CLAP_EVENT_NOTE_EXPRESSION: {
                auto& event = append<clap_event_note_expression_t>(head);
                in(event.expression_id); noteFields(in, event); in(event.value);
                break;
            }
            case CLAP_EVENT_TRANSPORT:
                transportFields(in, append<clap_event_transport_t>(head)); break;
            default: throw std::runtime_error("Unsupported event type in CLAP trace");
            }
        }
    }

    clap_input_events_t api{this,
        [](const clap_input_events_t* api) {
            return static_cast<std::uint32_t>(static_cast<const InputEvents*>(api->ctx)->items_.size());
        },
        [](const clap_input_events_t* api, std::uint32_t index) -> const clap_event_header_t* {
            const auto& items = static_cast<const InputEvents*>(api->ctx)->items_;
            if (index >= items.size()) return nullptr;
            return std::visit([](const auto& item) { return &item.header; }, items[index]);
        }};
    // Stress replays: re-timed and extended event lists.
    const std::vector<Event>& items() const noexcept { return items_; }
    void assign(std::vector<Event> items) { items_ = std::move(items); }
    void addParameter(clap_id id, double value, std::uint32_t time) {
        clap_event_header_t head{};
        head.space_id = CLAP_CORE_EVENT_SPACE_ID;
        head.type = CLAP_EVENT_PARAM_VALUE;
        head.time = time;
        auto& event = append<clap_event_param_value_t>(head);
        event.param_id = id;
        event.note_id = -1; event.port_index = -1; event.channel = -1; event.key = -1;
        event.value = value;
    }
    void sortByTime() {
        std::ranges::stable_sort(items_, {}, [](const Event& e) { return std::visit([](const auto& item) { return item.header.time; }, e); });
    }
private:
    template<class T> T& append(clap_event_header_t header) {
        header.size = sizeof(T);
        auto& item = items_.emplace_back(std::in_place_type<T>);
        auto& event = std::get<T>(item);
        event.header = header;
        return event;
    }
    std::vector<Event> items_;
};

class AudioThread {
public:
    AudioThread() : worker_([this] { loop(); }) {}
    ~AudioThread() {
        {
            const std::scoped_lock lock(mutex_);
            done_ = true;
        }
        ready_.notify_one();
        worker_.join();
    }
    bool isCurrent() const noexcept { return worker_.get_id() == std::this_thread::get_id(); }
    template<class Callable> void run(Callable&& call) {
        std::unique_lock lock(mutex_);
        job_ = [&call] { call(); };
        ready_.notify_one();
        finished_.wait(lock, [&] { return !job_; });
    }
private:
    void loop() {
        std::unique_lock lock(mutex_);
        for (;;) {
            ready_.wait(lock, [&] { return job_ || done_; });
            if (done_) return;
            lock.unlock();
            job_();
            lock.lock();
            job_ = nullptr;
            finished_.notify_one();
        }
    }
    bool done_{};
    std::mutex mutex_;
    std::condition_variable ready_, finished_;
    std::function<void()> job_;
    std::thread worker_;
};

struct Bus {
    void resize(std::uint32_t channels, std::uint32_t frames) {
        require(channels <= 64, "Too many audio channels in CLAP trace");
        samples.resize(std::size_t(channels) * std::max(frames, 1u));
        pointers.resize(channels);
        const auto stride = std::max(frames, 1u);
        for (std::uint32_t index = 0; index < channels; ++index)
            pointers[index] = samples.data() + std::size_t(index) * stride;
    }
    std::vector<float> samples;
    std::vector<float*> pointers;
};

class Profile {
public:
    Profile(bool enabled, std::size_t traceBytes) : enabled_(enabled) {
        if (enabled_) samples_.reserve(traceBytes / 32);
    }
    void resetSchedule() { next_ = {}; }
    clap_process_status process(const clap_plugin_t* plugin, const clap_process_t& process,
                                double rate, bool offline, const AllocationProbe* probe) {
        if (!enabled_) return plugin->process(plugin, &process);
        const bool paced = !offline && process.frames_count;
        const Nanoseconds budget(1e9 * process.frames_count / rate);
        if (paced) {
            if (next_ == Clock::time_point{}) next_ = Clock::now();
            else std::this_thread::sleep_until(next_);
        } else resetSchedule();
        const auto start = Clock::now();
        const auto status = plugin->process(plugin, &process);
        const auto end = Clock::now();
        const auto elapsed = Nanoseconds(end - start);
        if (probe) allocations_ += probe->count(plugin);
        if (elapsed > budget && process.frames_count) ++misses_;
        if (paced) {
            const auto endOfPeriod = next_ + std::chrono::duration_cast<Clock::duration>(budget);
            if (end > endOfPeriod || status == CLAP_PROCESS_ERROR) {
                ++underruns_;
                next_ = end;
            } else next_ = endOfPeriod;
            ++pacedCallbacks_;
        }
        samples_.push_back(elapsed.count());
        return status;
    }
    // `guardJson` is the plug-in's real-time guard report, or empty.
    void write(std::ostream& out, bool allocationProbe, const std::string& guardJson = {}, std::uint64_t guardAllocations = 0) {
        if (!guardJson.empty() && !allocationProbe) { allocationProbe = true; allocations_ = guardAllocations; }
        if (!enabled_) return;
        std::ranges::sort(samples_);
        const auto percentile = [&](std::size_t numerator, std::size_t denominator) {
            if (samples_.empty()) {
                out << "null";
                return;
            }
            const auto rank = (samples_.size() * numerator + denominator - 1) / denominator;
            out << samples_[rank - 1];
        };
        out << ",\n  \"realtime\": {\n"
            << "    \"measurement\": \"clap-process-wall-clock\",\n"
            << "    \"callback_count\": " << samples_.size() << ",\n"
            << "    \"paced_callback_count\": " << pacedCallbacks_ << ",\n"
            << "    \"p50_callback_ns\": ";
        percentile(1, 2);
        out << ",\n    \"p99_callback_ns\": ";
        percentile(99, 100);
        out << ",\n    \"p99_9_callback_ns\": ";
        percentile(999, 1000);
        out << ",\n    \"worst_callback_ns\": ";
        percentile(1, 1);
        out << ",\n    \"deadline_misses\": " << misses_
            << ",\n    \"allocation_scope\": "
            << (!guardJson.empty() ? "\"realtime-guard-cpp-new-in-audio-callbacks\"" : allocationProbe ? "\"plugin-cpp-new-on-callback-thread\"" : "null")
            << ",\n    \"allocations\": ";
        if (allocationProbe) out << allocations_; else out << "null";
        out << ",\n    \"underruns\": ";
        if (pacedCallbacks_) out << underruns_; else out << "null";
        out << ",\n    \"underrun_source\": \"simulated-playback-scheduler\""
            << ",\n    \"device_underruns\": null"
            << ",\n    \"guard\": " << (guardJson.empty() ? std::string("null") : guardJson) << "\n  }";
    }
private:
    bool enabled_;
    std::vector<double> samples_;
    Clock::time_point next_{};
    std::uint64_t pacedCallbacks_{}, misses_{}, underruns_{}, allocations_{};
};

struct Replay {
    Replay(bool profile, std::size_t traceBytes) : profile(profile, traceBytes), profiling(profile) {}
    ~Replay() {
        if (plugin) {
            if (processing) audio.run([&] { plugin->stop_processing(plugin); });
            if (active) plugin->deactivate(plugin);
            plugin->destroy(plugin);
        }
        if (entryInitialized) entry->deinit();
    }

    template<class Extension> const Extension* extension(const char* id) const {
        return static_cast<const Extension*>(plugin->get_extension(plugin, id));
    }

    void open(std::string_view module, const char* bundle, std::string_view id) {
        require(library.open(cell::Text(module)), "Could not open the CLAP module");
        entry = static_cast<const clap_plugin_entry_t*>(library.getFunction("clap_entry"));
        require(entry && clap_version_is_compatible(entry->clap_version) && entry->init(bundle),
                "Could not initialize CLAP entry");
        entryInitialized = true;
        const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        require(factory != nullptr, "Missing CLAP factory");
        for (std::uint32_t index = 0; index < factory->get_plugin_count(factory); ++index) {
            const auto* descriptor = factory->get_plugin_descriptor(factory, index);
            if (descriptor && descriptor->id && id == descriptor->id) {
                plugin = factory->create_plugin(factory, &host, descriptor->id);
                break;
            }
        }
        require(plugin != nullptr, "Trace plug-in ID was not found in the CLAP bundle");
        require(plugin->init(plugin), "Could not initialize the CLAP plug-in");
        if (stress.seed) {
            random.seed(stress.seed);
            if (const auto* params = extension<clap_plugin_params_t>(CLAP_EXT_PARAMS))
                for (std::uint32_t index = 0; index < params->count(plugin); ++index) {
                    clap_param_info_t info{};
                    if (params->get_info(plugin, index, &info) && !(info.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) &&
                        info.max_value > info.min_value)
                        automatable.push_back({info.id, info.min_value, info.max_value});
                }
        }
        if (!profiling && (stress.split || stress.rate || stress.seed)) {
            // Stress variants scan their output with the guard when it is linked.
            guard = extension<RealtimeGuardProbe>(realtimeGuardExtension);
            if (guard) { guard->enable(plugin, 2 /* audio */); guard->reset(plugin); }
        }
        if (profiling) {
            probe = extension<AllocationProbe>(allocationExtension);
            if (probe) probe->enable(plugin, true);
            // Checking builds report every unsafe call, not only allocations.
            guard = extension<RealtimeGuardProbe>(realtimeGuardExtension);
            if (guard) {
                guard->enable(plugin, 1 /* timing */ | 2 /* audio */);
                guard->reset(plugin);
            }
        }
    }

    void replay(Reader& in);
    void step(Op op, Reader& in);
    void block(Reader& in);

    cell::DynamicLibrary library;
    const clap_plugin_entry_t* entry{};
    const clap_plugin_t* plugin{};
    bool entryInitialized{}, active{}, processing{}, offline{};
    std::uint32_t maxBlock{}, minBlock{}, channels{};
    std::uint64_t callbacks{}, flushes{}, stateLoads{}, stateSaves{}, transportBlocks{}, inputEvents{}, outputEvents{}, editorEdits{}, processErrors{};
    double rate{};
    struct Configuration {
        double rate;
        std::uint32_t minFrames, maxFrames, channels;
    };
    std::vector<Configuration> configurations;
    AudioThread audio;
    const std::thread::id mainThread = std::this_thread::get_id();
    std::atomic<bool> mainCallback{};
    Profile profile;
    bool profiling;
    const AllocationProbe* probe{};
    const RealtimeGuardProbe* guard{};
    // Stress variants. A zero field keeps the recorded behaviour.
    struct Stress {
        std::uint32_t split{};   // process each block in pieces of this size
        double rate{};           // activate at this sample rate instead
        std::uint64_t seed{};    // add random parameter automation
    } stress;
    bool strict = true;          // compare process status and saved state with the recording
    bool capture{};              // keep every output sample
    std::vector<std::vector<float>> captured;
    std::uint32_t largestBlock{};
    std::mt19937_64 random;
    struct Automatable { clap_id id; double minimum, maximum; };
    std::vector<Automatable> automatable;
    InputEvents pieceEvents;
    InputEvents events;
    Bus output;
    std::array<Bus, 2> inputs;
    clap_output_events_t outgoing{this,
        [](const clap_output_events_t* events, const clap_event_header_t*) {
            ++static_cast<Replay*>(events->ctx)->outputEvents;
            return true;
        }};
    const clap_host_thread_check_t threadCheck{
        [](const clap_host_t* host) {
            return static_cast<const Replay*>(host->host_data)->mainThread == std::this_thread::get_id();
        },
        [](const clap_host_t* host) { return static_cast<const Replay*>(host->host_data)->audio.isCurrent(); }};
    const clap_host_t host{CLAP_VERSION, this, "Cell Doctor", "Cell", "", "1",
        [](const clap_host_t* host, const char* id) -> const void* {
            if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0)
                return &static_cast<const Replay*>(host->host_data)->threadCheck;
            return nullptr;
        },
        [](const clap_host_t*) {}, [](const clap_host_t*) {},
        [](const clap_host_t* host) { static_cast<Replay*>(host->host_data)->mainCallback = true; }};
};

void Replay::block(Reader& in) {
    require(processing, "Process occurred outside the CLAP processing lifecycle");
    clap_process_t process{};
    in(process.frames_count, process.steady_time);
    require(process.frames_count <= maxBlock, "Block exceeds its CLAP activation limit");
    const bool transportPresent = flag(in);
    const bool copyAudio = flag(in);
    clap_event_transport_t transport{};
    if (transportPresent) {
        transport.header = {sizeof(transport), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        transportFields(in, transport);
        process.transport = &transport;
        ++transportBlocks;
    }

    std::uint32_t outputWidth{}, inputCount{};
    in(outputWidth, inputCount);
    require(channels == outputWidth && inputCount <= inputs.size(), "Invalid CLAP audio layout in trace");
    std::array<clap_audio_buffer_t, 2> inputPorts{};
    for (std::uint32_t index = 0; index < inputCount; ++index) {
        auto& input = inputs[index];
        auto& port = inputPorts[index];
        in(port.channel_count, port.constant_mask, port.latency);
        input.resize(port.channel_count, process.frames_count);
        for (auto& channel : input.pointers) {
            if (!flag(in)) channel = nullptr;
            else if (copyAudio) {
                const auto samples = in.raw(sizeof(float) * process.frames_count);
                std::memcpy(channel, samples.data(), samples.size());
            } else std::fill_n(channel, process.frames_count, 0.f);
        }
        if (port.channel_count) port.data32 = input.pointers.data();
    }
    output.resize(outputWidth, process.frames_count);
    clap_audio_buffer_t outputPort{output.pointers.data(), nullptr, outputWidth};
    events.decode(in, process.frames_count);
    inputEvents += events.api.size(&events.api);
    process.audio_inputs = inputPorts.data();
    process.audio_inputs_count = inputCount;
    process.audio_outputs = &outputPort;
    process.audio_outputs_count = 1;
    process.in_events = &events.api;
    process.out_events = &outgoing;
    require(in.get<Op>() == Op::result, "Missing recorded CLAP process result");
    const auto expected = in.get<clap_process_status>();
    largestBlock = std::max(largestBlock, process.frames_count);
    if (stress.seed && !automatable.empty() && process.frames_count) {
        const auto count = 1 + random() % 3;
        for (std::uint64_t n = 0; n < count; ++n) {
            const auto& target = automatable[random() % automatable.size()];
            const double unit = double(random() >> 11) * 0x1.0p-53;
            events.addParameter(target.id, target.minimum + unit * (target.maximum - target.minimum), std::uint32_t(random() % process.frames_count));
        }
        events.sortByTime();
    }
    const auto run = [&](const clap_process_t& piece) {
        clap_process_status status{};
        audio.run([&] { status = profile.process(plugin, piece, rate, offline, probe); });
        ++callbacks;
        if (status == CLAP_PROCESS_ERROR) ++processErrors;
        return status;
    };
    if (!stress.split || process.frames_count <= stress.split) {
        const auto status = run(process);
        if (strict) require(status == expected, "CLAP process status differed from the original callback");
    } else {
        // The same audio and events in smaller blocks. Events move to the
        // piece containing their frame, re-timed from that piece's start.
        std::array<std::vector<float*>, 2> inputPointers;
        std::vector<float*> outputPointers(output.pointers.size());
        for (std::uint32_t begin = 0; begin < process.frames_count; begin += stress.split) {
            const auto frames = std::min(stress.split, process.frames_count - begin);
            const bool last = begin + frames >= process.frames_count;
            std::vector<Event> pieceItems;
            for (auto item : events.items()) {
                const auto time = std::visit([](const auto& e) { return e.header.time; }, item);
                const auto at = std::min(time, process.frames_count - 1);
                if (at < begin || (at >= begin + frames && !last)) continue;
                std::visit([&](auto& e) { e.header.time = std::min(at - begin, frames - 1); }, item);
                pieceItems.push_back(item);
            }
            pieceEvents.assign(std::move(pieceItems));
            clap_process_t piece = process;
            piece.frames_count = frames;
            if (piece.steady_time >= 0) piece.steady_time += begin;
            std::array<clap_audio_buffer_t, 2> pieceInputs{};
            for (std::uint32_t index = 0; index < process.audio_inputs_count; ++index) {
                pieceInputs[index] = process.audio_inputs[index];
                inputPointers[index].assign(inputs[index].pointers.begin(), inputs[index].pointers.end());
                for (auto& pointer : inputPointers[index]) if (pointer) pointer += begin;
                if (pieceInputs[index].channel_count) pieceInputs[index].data32 = inputPointers[index].data();
            }
            for (std::size_t c = 0; c < outputPointers.size(); ++c) outputPointers[c] = output.pointers[c] + begin;
            clap_audio_buffer_t pieceOutput{outputPointers.data(), nullptr, process.audio_outputs[0].channel_count};
            piece.audio_inputs = pieceInputs.data();
            piece.audio_outputs = &pieceOutput;
            piece.in_events = &pieceEvents.api;
            if (run(piece) == CLAP_PROCESS_ERROR) break;
        }
    }
    if (capture) {
        captured.resize(output.pointers.size());
        for (std::size_t c = 0; c < output.pointers.size(); ++c)
            captured[c].insert(captured[c].end(), output.pointers[c], output.pointers[c] + process.frames_count);
    }
}

void Replay::step(Op op, Reader& in) {
    switch (op) {
    case Op::activate: {
        require(!active, "CLAP plug-in activated twice");
        in(rate, minBlock, maxBlock, channels);
        require(std::isfinite(rate) && rate >= 1000 && rate <= 768000 &&
                minBlock > 0 && minBlock <= maxBlock && maxBlock <= maxFrames &&
                channels > 0 && channels <= 64, "Invalid CLAP activation in trace");
        if (const auto* configs = extension<clap_plugin_audio_ports_config_t>(CLAP_EXT_AUDIO_PORTS_CONFIG)) {
            bool configured = false;
            for (std::uint32_t index = 0; index < configs->count(plugin); ++index) {
                clap_audio_ports_config_t info{};
                if (configs->get(plugin, index, &info) && info.main_output_channel_count == channels) {
                    configured = configs->select(plugin, info.id);
                    break;
                }
            }
            require(configured, "Could not select recorded CLAP port configuration");
        }
        if (stress.rate) rate = stress.rate;
        if (stress.split) minBlock = std::min(minBlock, stress.split);
        require(plugin->activate(plugin, rate, minBlock, maxBlock), "CLAP activation failed");
        active = true;
        configurations.push_back({rate, minBlock, maxBlock, channels});
        break;
    }
    case Op::deactivate:
        require(active && !processing, "Invalid CLAP deactivation");
        plugin->deactivate(plugin);
        active = false;
        break;
    case Op::start:
        require(active && !processing, "Invalid CLAP start-processing call");
        audio.run([&] { processing = plugin->start_processing(plugin); });
        require(processing, "Could not start CLAP audio processing");
        profile.resetSchedule();
        break;
    case Op::stop:
        require(processing, "Invalid CLAP stop-processing call");
        audio.run([&] { plugin->stop_processing(plugin); });
        processing = false;
        break;
    case Op::reset:
        require(active, "CLAP reset outside activation");
        audio.run([&] { plugin->reset(plugin); });
        profile.resetSchedule();
        break;
    case Op::process:
        block(in);
        break;
    case Op::flush: {
        const auto* params = extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
        require(params != nullptr, "CLAP target has no parameter interface");
        events.decode(in, maxFrames);
        inputEvents += events.api.size(&events.api);
        const auto flush = [&] { params->flush(plugin, &events.api, &outgoing); };
        if (active) audio.run(flush); else flush();
        ++flushes;
        break;
    }
    case Op::load: {
        const auto* state = extension<clap_plugin_state_t>(CLAP_EXT_STATE);
        require(state != nullptr, "CLAP target has no state interface");
        const bool expected = flag(in);
        auto bytes = in.blob();
        const clap_istream_t stream{&bytes, [](const clap_istream_t* stream, void* dest, std::uint64_t size) {
            auto& source = *static_cast<std::span<const std::byte>*>(stream->ctx);
            const auto count = std::min<std::uint64_t>(source.size(), size);
            if (count) std::memcpy(dest, source.data(), count);
            source = source.subspan(static_cast<std::size_t>(count));
            return static_cast<std::int64_t>(count);
        }};
        require(state->load(plugin, &stream) == expected, "CLAP state load acceptance differed");
        ++stateLoads;
        break;
    }
    case Op::save: {
        const auto* state = extension<clap_plugin_state_t>(CLAP_EXT_STATE);
        require(state != nullptr, "CLAP target has no state interface");
        auto bytes = in.blob();
        const clap_ostream_t stream{&bytes, [](const clap_ostream_t* stream, const void* data, std::uint64_t size) -> std::int64_t {
            auto& expected = *static_cast<std::span<const std::byte>*>(stream->ctx);
            if (size > expected.size() || (size && std::memcmp(data, expected.data(), size))) return -1;
            expected = expected.subspan(static_cast<std::size_t>(size));
            return static_cast<std::int64_t>(size);
        }};
        if (strict) require(state->save(plugin, &stream) && bytes.empty(), "CLAP state snapshot differed");
        else {
            // Variants change parameters, so only a successful save is required.
            const clap_ostream_t sink{nullptr, [](const clap_ostream_t*, const void*, std::uint64_t size) { return std::int64_t(size); }};
            require(state->save(plugin, &sink), "CLAP state save failed during a stress replay");
        }
        ++stateSaves;
        break;
    }
    case Op::render: {
        const auto* render = extension<clap_plugin_render_t>(CLAP_EXT_RENDER);
        const auto mode = in.get<clap_plugin_render_mode>();
        require((mode == CLAP_RENDER_REALTIME || mode == CLAP_RENDER_OFFLINE) &&
                render && render->set(plugin, mode), "CLAP target rejected recorded render mode");
        offline = mode == CLAP_RENDER_OFFLINE;
        profile.resetSchedule();
        break;
    }
    case Op::preset: {
        const auto* presets = extension<clap_plugin_preset_load_t>(CLAP_EXT_PRESET_LOAD);
        const std::string key(in.string());
        require(presets && presets->from_location(plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key.c_str()),
                "CLAP target rejected recorded preset recall");
        break;
    }
    case Op::editor: {
        const auto* editor = extension<EditorProbe>(editorExtension);
        const auto count = in.get<std::uint32_t>();
        require(editor && count && count <= maxEvents, "Invalid editor batch or missing Cell editor replay interface");
        for (std::uint32_t index = 0; index < count; ++index) {
            clap_id parameter{};
            std::uint8_t type{};
            double value{};
            in(parameter, type, value);
            require(editor->edit(plugin, parameter, type, value), "CLAP target rejected a recorded editor edit");
        }
        editorEdits += count;
        break;
    }
    case Op::incomplete:
        throw std::runtime_error("Incomplete recording (capacity, unsupported input, or overlapping host callbacks)");
    default:
        throw std::runtime_error("Invalid command in CLAP trace");
    }
}

void Replay::replay(Reader& in) {
    for (std::size_t index = 1; ; ++index) {
        try {
            const auto op = in.get<Op>();
            if (op == Op::end) {
                require(in.empty() && !active && !processing, "Invalid end of CLAP recording");
                require(callbacks || flushes || stateLoads || stateSaves || editorEdits, "Recording contains no interactions");
                return;
            }
            step(op, in);
            if (mainCallback.exchange(false)) plugin->on_main_thread(plugin);
        } catch (const std::exception& error) {
            throw std::runtime_error("Trace command " + std::to_string(index) + ": " + error.what());
        }
    }
}

void verifySignature(Reader& in) {
    const auto magic = in.raw(signature.size());
    require(std::memcmp(magic.data(), signature.data(), signature.size()) == 0, "Unrecognized CLAP trace version");
}
} // namespace

struct StressResult {
    std::string name, status = "passed", detail, guard;
    std::uint64_t callbacks{}, processErrors{};
    double differenceDb = -1000, peakDb = -1000;
    std::uint64_t nan{}, infinite{};
};

double decibels(double value) { return value > 0 ? 20 * std::log10(value) : -1000; }

// Replays the trace again in a fresh plug-in instance under one variant.
StressResult stressVariant(std::span<const std::string> args, std::span<const std::byte> bytes, std::string_view id,
                           const std::string& name, Replay::Stress stress, const std::vector<std::vector<float>>* baseline) {
    StressResult result;
    result.name = name;
    Replay replay(false, bytes.size());
    replay.stress = stress;
    replay.strict = false;
    replay.capture = true;
    try {
        replay.open(args[1], args[2].c_str(), id);
        Reader in(bytes);
        verifySignature(in);
        (void)in.string();
        replay.replay(in);
    } catch (const std::exception& error) {
        result.status = "failed";
        result.detail = error.what();
    }
    result.callbacks = replay.callbacks;
    result.processErrors = replay.processErrors;
    double peak = 0, difference = 0;
    for (std::size_t c = 0; c < replay.captured.size(); ++c)
        for (std::size_t i = 0; i < replay.captured[c].size(); ++i) {
            const float x = replay.captured[c][i];
            if (std::isnan(x)) { ++result.nan; continue; }
            if (std::isinf(x)) { ++result.infinite; continue; }
            peak = std::max(peak, double(std::fabs(x)));
            if (baseline && c < baseline->size() && i < (*baseline)[c].size())
                difference = std::max(difference, double(std::fabs(x - (*baseline)[c][i])));
        }
    result.peakDb = decibels(peak);
    if (baseline) result.differenceDb = decibels(difference);
    const auto fail = [&](std::string why) { if (result.status == "passed") { result.status = "failed"; result.detail = std::move(why); } };
    if (result.processErrors) fail("process returned CLAP_PROCESS_ERROR");
    if (result.nan || result.infinite) fail("output contains NaN or infinite samples");
    if (result.peakDb > 40) fail("output exceeded +40 dBFS");
    if (baseline) {
        std::size_t expected = 0, actual = 0;
        for (const auto& channel : *baseline) expected += channel.size();
        for (const auto& channel : replay.captured) actual += channel.size();
        if (expected != actual) fail("rendered a different number of samples");
        // Sample-accurate processing should not depend on block size.
        else if (result.differenceDb > -120) fail("output depends on block size");
    }
    if (replay.guard && replay.plugin) {
        std::vector<char> buffer(replay.guard->report(replay.plugin, nullptr, 0) + 1u);
        replay.guard->report(replay.plugin, buffer.data(), std::uint32_t(buffer.size()));
        result.guard = buffer.data();
        if (result.guard.find("\"audio\": []") == std::string::npos && result.guard.find("\"audio\"") != std::string::npos)
            fail("the real-time guard found bad audio samples");
    }
    return result;
}

int run(std::span<const std::string> args) try {
    bool realtime = false, stressing = false, accessibility = false;
    for (std::size_t index = 5; index < args.size(); ++index) {
        if (args[index] == "--realtime") realtime = true;
        else if (args[index] == "--stress") stressing = true;
        else if (args[index] == "--accessibility") accessibility = true;
        else throw std::runtime_error("Unknown option " + args[index]);
    }
    require(args.size() >= 5 && args.size() <= 8,
            "Usage: cell-doctor-clap MODULE BUNDLE TRACE REPORT [--realtime] [--stress] [--accessibility]");
    const auto bytes = cell::files::readBounded(std::filesystem::path(reinterpret_cast<const char8_t*>(args[3].c_str())), maxBytes);
    Reader in(bytes);
    verifySignature(in);
    const auto id = in.string();
    require(!id.empty() && id.size() <= 1024 && id.find('\0') == id.npos, "Invalid CLAP trace plug-in ID");
    // Reject a known incomplete trace before loading any plug-in code.
    require(bytes.back() == static_cast<std::byte>(Op::end),
            "Incomplete CLAP recording (truncation, capacity, unsupported input, or overlapping host calls)");
    Replay replay(realtime, bytes.size());
    replay.capture = stressing;
    replay.open(args[1], args[2].c_str(), id);
    // Audit a fresh offscreen editor before the replay changes any state.
    std::string accessibilityJson;
    bool accessibilityFailed = false;
    if (accessibility) {
        if (const auto* probe = replay.extension<AccessibilityProbe>(accessibilityExtension)) {
            std::vector<char> buffer(probe->audit(replay.plugin, nullptr, 0) + 1u);
            probe->audit(replay.plugin, buffer.data(), std::uint32_t(buffer.size()));
            accessibilityJson = buffer.data();
            accessibilityFailed = accessibilityJson.find("\"errors\": 0,") == std::string::npos;
            std::cout << "Accessibility: " << accessibilityJson << '\n';
        } else {
            accessibilityJson = "null";
            std::cout << "Accessibility: the plug-in has no native Cell editor to audit\n";
        }
    }
    std::string failure;
    try { replay.replay(in); }
    catch (const std::exception& error) { failure = error.what(); }
    std::ofstream report(std::filesystem::path(reinterpret_cast<const char8_t*>(args[4].c_str())), std::ios::binary | std::ios::trunc);
    report << std::setprecision(12) << "{\n  \"schema\": \"cell.doctor.clap.v1\","
           << "\n  \"status\": \"" << (failure.empty() ? "passed" : "failed") << "\","
           << "\n  \"callbacks\": " << replay.callbacks
           << ",\n  \"process_errors\": " << replay.processErrors
           << ",\n  \"editor_edits\": " << replay.editorEdits
           << ",\n  \"input_events\": " << replay.inputEvents
           << ",\n  \"output_events\": " << replay.outputEvents
           << ",\n  \"transport_blocks\": " << replay.transportBlocks
           << ",\n  \"flushes\": " << replay.flushes
           << ",\n  \"state_loads\": " << replay.stateLoads
           << ",\n  \"state_saves\": " << replay.stateSaves;
    report << ",\n  \"activation_configurations\": [";
    const char* separator = "";
    for (const auto& config : replay.configurations) {
        report << separator << "\n    {\"sample_rate\": " << config.rate
               << ", \"min_frames\": " << config.minFrames << ", \"max_frames\": "
               << config.maxFrames << ", \"output_channels\": " << config.channels << '}';
        separator = ",";
    }
    if (!replay.configurations.empty()) report << "\n  ";
    report << ']';
    std::string guardJson;
    std::uint64_t guardAllocations = 0;
    if (replay.guard && replay.plugin) {
        std::vector<char> buffer(replay.guard->report(replay.plugin, nullptr, 0) + 1u);
        replay.guard->report(replay.plugin, buffer.data(), std::uint32_t(buffer.size()));
        guardJson = buffer.data();
        guardAllocations = replay.guard->count(replay.plugin, 0 /* allocation */);
    }
    replay.profile.write(report, replay.probe != nullptr, guardJson, guardAllocations);
    if (accessibility) report << ",\n  \"accessibility\": " << accessibilityJson;
    if (!guardJson.empty()) std::cout << "Real-time guard: " << guardJson << '\n';
    bool stressFailed = false;
    if (stressing && failure.empty()) {
        std::vector<StressResult> results;
        {
            // The recorded block sizes and rate are checked for stability too.
            StressResult recorded;
            recorded.name = "recorded";
            recorded.callbacks = replay.callbacks;
            recorded.processErrors = replay.processErrors;
            double peak = 0;
            for (const auto& channel : replay.captured)
                for (const float x : channel) {
                    if (std::isnan(x)) ++recorded.nan;
                    else if (std::isinf(x)) ++recorded.infinite;
                    else peak = std::max(peak, double(std::fabs(x)));
                }
            recorded.peakDb = decibels(peak);
            if (recorded.nan || recorded.infinite) { recorded.status = "failed"; recorded.detail = "output contains NaN or infinite samples"; }
            else if (recorded.peakDb > 40) { recorded.status = "failed"; recorded.detail = "output exceeded +40 dBFS"; }
            results.push_back(std::move(recorded));
        }
        for (std::uint32_t split : {1u, 7u, 32u})
            if (split < replay.largestBlock)
                results.push_back(stressVariant(args, bytes, id, "block-" + std::to_string(split), {split, 0, 0}, &replay.captured));
        for (double rate : {44100.0, 96000.0, 192000.0})
            if (rate != replay.rate)
                results.push_back(stressVariant(args, bytes, id, "rate-" + std::to_string(int(rate)), {0, rate, 0}, nullptr));
        for (std::uint64_t seed : {1u, 2u, 3u})
            results.push_back(stressVariant(args, bytes, id, "automation-seed-" + std::to_string(seed), {0, 0, seed}, nullptr));
        const auto number = [](double value) { std::ostringstream text; text << std::setprecision(4) << value; return text.str(); };
        report << ",\n  \"stress\": {\n    \"variants\": [";
        for (std::size_t i = 0; i < results.size(); ++i) {
            const auto& r = results[i];
            stressFailed = stressFailed || r.status != "passed";
            report << (i ? "," : "") << "\n      {\"name\": \"" << r.name << "\", \"status\": \"" << r.status << "\", \"callbacks\": " << r.callbacks
                   << ", \"process_errors\": " << r.processErrors << ", \"peak_db\": " << number(r.peakDb)
                   << ", \"difference_db\": " << (r.name.starts_with("block-") ? number(r.differenceDb) : "null")
                   << ", \"nan\": " << r.nan << ", \"infinite\": " << r.infinite << ", \"detail\": \"";
            for (char c : r.detail) report << (c == '"' || c == '\\' ? "_" : std::string(1, c));
            report << "\", \"guard\": " << (r.guard.empty() ? "null" : r.guard) << "}";
            std::cout << "Stress " << r.name << ": " << r.status;
            if (r.name.starts_with("block-")) std::cout << " (difference " << number(r.differenceDb) << " dB)";
            if (!r.detail.empty()) std::cout << " - " << r.detail;
            std::cout << '\n';
        }
        report << "\n    ],\n    \"status\": \"" << (stressFailed ? "failed" : "passed") << "\"\n  }";
    }
    report << "\n}\n";
    report.close();
    require(bool(report), "Could not write the CLAP replay report");
    if (!failure.empty()) throw std::runtime_error(failure);
    if (stressFailed) throw std::runtime_error("A stress replay failed (see \"stress\" in the report)");
    if (accessibilityFailed) throw std::runtime_error("The accessibility audit found errors (see \"accessibility\" in the report)");
    std::cout << "Completed " << replay.callbacks << " CLAP process callbacks\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int index = 0; index < argc; ++index) {
        const auto utf8 = std::filesystem::path(argv[index]).u8string();
        args.emplace_back(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }
    return run(args);
}
#else
int main(int argc, char** argv) {
    const std::vector<std::string> args(argv, argv + argc);
    return run(args);
}
#endif
