// Original Cell Framework implementation; see LICENSE.
// A bounded, silent playback probe. Decode and allocate before starting the device.
#include <cell/audio_device.hpp>
#include <cell/graph_project.hpp>
#include <cell/hash.hpp>
#include <cell/json.hpp>
#include <cell/realtime.hpp>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#if defined(__linux__)
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#endif

namespace {
using namespace cell;
using namespace std::chrono;
using Clock = steady_clock;
using json::Value;

unsigned number(const char* arg, unsigned low, unsigned high) {
    const std::string_view text(arg);
    unsigned n{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), n);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || n < low || n > high)
        throw std::invalid_argument("Invalid callback probe argument");
    return n;
}

std::int64_t stamp(Clock::time_point t) noexcept {
    return duration_cast<nanoseconds>(t.time_since_epoch()).count();
}

struct Snapshot {
    int cpu = -1;
    std::int64_t threadNs = -1, preemptions = -1, voluntary = -1, minor = -1, major = -1;
};

Snapshot snapshot(bool paced) noexcept {
    Snapshot result;
#if defined(__linux__)
    result.cpu = sched_getcpu();
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        result.threadNs = std::int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
    // Never request resource statistics on the device callback.
    rusage usage{};
    if (paced && getrusage(RUSAGE_THREAD, &usage) == 0) {
        result.preemptions = usage.ru_nivcsw;
        result.voluntary = usage.ru_nvcsw;
        result.minor = usage.ru_minflt;
        result.major = usage.ru_majflt;
    }
#else
    (void)paced;
#endif
    return result;
}

struct Event {
    Snapshot before, after;
    std::int64_t start{}, end{}, scheduled{};
    unsigned offset{}, count{}, requested{};
    std::uint64_t batches{}, workerNodes{}, slowJoins{}, fallbacks{};
    double waitNs{};
};

struct Probe {
    graph::Player player;
    AudioBlock<float> audio;
    unsigned rate, quantum;
    std::optional<microseconds> reserve;
    std::vector<Event> trace;
    std::atomic<bool> finished{};
    unsigned cursor{}, used{};
    bool failed{};
    Clock::time_point origin{};

    Probe(const graph::Document& doc, AudioBlock<float> data, unsigned threads, unsigned frames, unsigned minimum,
          std::optional<microseconds> margin)
        : player(doc, {double(doc.sampleRate()), frames, 2},
                 std::make_shared<graph::RenderPool>(threads, minimum, graph::WorkerPriority::normal,
                                                     graph::SchedulingPolicy::adaptive)),
          audio(data), rate(static_cast<unsigned>(doc.sampleRate())), quantum(frames), reserve(margin),
          trace(std::min(65536u, data.frames)) {}

    Clock::duration durationOf(unsigned frames) const noexcept {
        return duration_cast<Clock::duration>(duration<double>(double(frames) / rate));
    }

    void run(unsigned frames, bool paced) noexcept {
        if (!frames || finished.load(std::memory_order_relaxed)) return;
        if (used == trace.size()) {
            failed = true;
            finished.store(true, std::memory_order_release);
            return;
        }
        auto& e = trace[used++];
        e.offset = cursor;
        e.requested = frames;
        e.count = std::min(frames, audio.frames - cursor);
        const auto prior = player.renderStats();
        e.before = snapshot(paced);
        const auto start = Clock::now();
        if (paced && !cursor) origin = start;
        const auto release = paced ? origin + durationOf(cursor) : start;
        const auto cutoff = reserve ? release + durationOf(frames) - *reserve : graph::DispatchCutoff::max();
        // A native backend can deliver a quantum larger than requested.
        const unsigned end = cursor + e.count;
        while (cursor < end) {
            const unsigned count = std::min(quantum, end - cursor);
            if (!player.process(audio.slice(cursor, count), {}, cutoff)) {
                failed = true;
                break;
            }
            cursor += count;
        }
        e.end = stamp(Clock::now());
        e.after = snapshot(paced);
        e.start = stamp(start);
        e.scheduled = stamp(release);
        const auto stats = player.renderStats();
        e.batches = stats.parallelBatches - prior.parallelBatches;
        e.workerNodes = stats.workerNodes - prior.workerNodes;
        e.slowJoins = stats.slowJoins - prior.slowJoins;
        e.fallbacks = stats.deadlineFallbacks - prior.deadlineFallbacks;
        e.waitNs = stats.joinWaitNanoseconds - prior.joinWaitNanoseconds;
        if (failed || cursor == audio.frames) finished.store(true, std::memory_order_release);
    }

    static void callback(void* owner, float* out, const float*, unsigned frames) noexcept {
        std::fill_n(out, std::size_t(frames) * 2, 0.f);
        static_cast<Probe*>(owner)->run(frames, false);
    }

    void paced() {
        ScopedNoDenormals guard;
        while (!finished.load(std::memory_order_acquire)) {
            if (cursor) std::this_thread::sleep_until(origin + durationOf(cursor));
            run(quantum, true);
        }
    }
};

struct Options {
    audio::Backend backend = audio::Backend::automatic;
    std::string output, usb;
    unsigned periods = 2, minimum = 256;
    bool exactPeriod = false;
};

audio::Backend backendFor(std::string_view mode) {
    if (mode == "--pulse") return audio::Backend::pulse;
    if (mode == "--alsa") return audio::Backend::alsa;
    if (mode == "--device") return audio::Backend::automatic;
    throw std::invalid_argument("Expected --device, --pulse or --alsa");
}

std::string usbId(std::string value) {
    if (value.size() != 9 || value[4] != ':') return {};
    for (unsigned i = 0; i < value.size(); ++i) {
        if (i == 4) continue;
        auto& c = value[i];
        if (c >= 'A' && c <= 'F') c = char(c - 'A' + 'a');
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return {};
    }
    return value;
}

Options parseOptions(std::string_view mode, int first, int argc, char** argv) {
    Options options;
    if (mode != "--paced") options.backend = backendFor(mode);
    bool periodsSet = false, minimumSet = false;
    while (first < argc) {
        const std::string_view key(argv[first++]);
        if (key == "--min-frames" && !minimumSet && first < argc) {
            options.minimum = number(argv[first++], 1, 4096);
            minimumSet = true;
            continue;
        }
        if (mode == "--paced") throw std::invalid_argument("Device arguments require device playback");
        if (key == "--exact-period" && !options.exactPeriod) {
            options.exactPeriod = true;
            continue;
        }
        if (first == argc) throw std::invalid_argument("Missing device argument");
        const auto* value = argv[first++];
        if (key == "--output" && options.output.empty() && *value)
            options.output = value;
        else if (key == "--periods" && !periodsSet) {
            options.periods = number(value, 1, 64);
            periodsSet = true;
        } else if (key == "--require-usb" && options.usb.empty()) {
            options.usb = usbId(value);
            if (options.usb.empty()) throw std::invalid_argument("Expected USB VID:PID as four hex digits each");
        } else throw std::invalid_argument("Invalid or duplicate device argument");
    }
    if (!options.usb.empty() && (mode != "--alsa" || !options.output.starts_with("hw:")))
        throw std::invalid_argument("--require-usb needs --alsa and --output hw:CARD,DEVICE");
    return options;
}

#ifdef CELL_GRAPH_DEVICE
void listOutputs(audio::Backend backend) {
    audio::Device device;
    const auto list = device.enumerate(backend);
    Value::Array items;
    for (const auto& item : list.outputs)
        items.emplace_back(Value::Object{{"id", Value(item.id)}, {"name", Value(item.name)},
                                         {"default", Value(item.defaultDevice)}});
    std::cout << json::write(Value(Value::Object{{"backend", Value(audio::backendName(list.backend))},
                                                {"outputs", Value(std::move(items))}})) << '\n';
}

struct Stream {
    audio::LinuxPlaybackInfo info;
    std::string usb;
};

Stream inspect(audio::Device& device, const Options& options, unsigned requestedFrames) {
    Stream stream;
#if defined(__linux__) && !defined(__ANDROID__)
    if (auto info = device.linuxPlaybackInfo()) stream.info = std::move(*info);
    if (const auto& hw = stream.info.alsaHardware) {
        std::ifstream file("/proc/asound/card" + std::to_string(hw->card) + "/usbid");
        std::string value;
        if (file >> value) stream.usb = usbId(value);
    }
#else
    (void)device;
#endif
    if (!options.usb.empty()) {
        const auto& hw = stream.info.alsaHardware;
        if (!hw || options.output != "hw:" + std::to_string(hw->card) + "," + std::to_string(hw->device) ||
            stream.info.endpoint != options.output || stream.usb != options.usb)
            throw std::runtime_error("Cannot verify the selected ALSA hardware and USB VID:PID");
    }
    if (options.exactPeriod && stream.info.periodFrames != requestedFrames)
        throw std::runtime_error("Exact period unavailable. Requested " + std::to_string(requestedFrames) +
                                 " frames, observed " + std::to_string(stream.info.periodFrames) + " (0 means unknown)");
    return stream;
}
#endif

Value deviceRun(Probe& probe, const Options& options) {
#ifdef CELL_GRAPH_DEVICE
    audio::Device device;
    audio::DeviceConfig config;
    config.inputChannels = 0;
    config.periodFrames = probe.quantum;
    config.sampleRate = probe.rate;
    config.backend = options.backend;
    config.output = options.output;
    config.periods = options.periods;
    std::string selectedName;
    if (!config.output.empty()) {
        const auto outputs = device.enumerate(config.backend).outputs;
        const auto found = std::find_if(outputs.begin(), outputs.end(),
            [&](const auto& item) { return item.id == config.output; });
        if (found == outputs.end()) throw std::invalid_argument("Output ID unavailable. Use --list-outputs");
        selectedName = found->name;
    }
    const auto format = device.open(config, Probe::callback, &probe);
    if (!device.isOpen() || format.sampleRate != probe.rate || format.outputChannels != 2)
        throw std::runtime_error("Exact stereo output unavailable. " + device.error());
    const bool pulse = format.backend == audio::Backend::pulse;
    const auto initial = inspect(device, options, probe.quantum);
    if (pulse && !config.output.empty() && initial.info.endpoint != config.output)
        throw std::runtime_error("PulseAudio opened a different sink or could not verify the selected sink");
#if defined(CELL_EXPERIMENTAL_PULSE_REMAINDERS)
    constexpr bool deferRemainders = true;
#else
    constexpr bool deferRemainders = false;
#endif
    const auto timeout = Clock::now() + probe.durationOf(probe.audio.frames) + seconds(15);
    Value::Array windows;
    auto previous = stamp(Clock::now());
    std::uint64_t observed = 0;
    if (!device.start()) throw std::runtime_error("Device start failed. " + device.error());
    const auto sample = [&] {
        const auto before = stamp(Clock::now());
        const auto stats = device.stats();
        if (pulse && stats.serverPlaybackUnderruns > observed) {
            windows.emplace_back(Value::Object{{"fromNs", Value(previous)}, {"toNs", Value(stamp(Clock::now()))},
                {"count", Value(stats.serverPlaybackUnderruns - observed)}});
            observed = stats.serverPlaybackUnderruns;
        }
        previous = before;
        return stats;
    };
    while (!probe.finished.load(std::memory_order_acquire)) {
        const auto stats = sample();
        if (stats.interrupted || !stats.running || Clock::now() > timeout) break;
        std::this_thread::sleep_for(milliseconds(2));
    }
    device.stop();
    const auto stats = sample();
    if (!probe.finished.load(std::memory_order_acquire) || stats.interrupted)
        throw std::runtime_error("Device interrupted or playback timed out");
    const auto final = inspect(device, options, probe.quantum);
    const auto& info = final.info;
    if (initial.info.endpoint != info.endpoint || initial.usb != final.usb ||
        initial.info.periodFrames != info.periodFrames || initial.info.bufferFrames != info.bufferFrames)
        throw std::runtime_error("Playback endpoint or buffer settings changed during measurement");
    const auto& hw = info.alsaHardware;
    const auto beginCount = initial.info.alsaWriteEpipeEvents;
    const auto endCount = info.alsaWriteEpipeEvents;
    Value writeTrace;
#if defined(__linux__) && !defined(__ANDROID__)
    if (beginCount && endCount && *endCount >= *beginCount) {
        if (const auto errors = device.alsaWriteEpipeTrace()) {
            Value::Array entries;
            for (auto i = *beginCount; i < errors->size() && i < *endCount; ++i) {
                const auto& entry = (*errors)[i];
                entries.emplace_back(Value::Object{{"atNs", Value(entry.atNs)},
                                                    {"callbacksCompleted", Value(entry.callbacksCompleted)}});
            }
            writeTrace = Value(std::move(entries));
        }
    }
#endif
    return Value(Value::Object{{"backend", Value(audio::backendName(format.backend))},
        {"requestedOutput", config.output.empty() ? Value{} : Value(config.output)},
        {"selectedName", selectedName.empty() ? Value{} : Value(selectedName)},
        {"openedEndpoint", info.endpoint.empty() ? Value{} : Value(info.endpoint)},
        {"requestedPeriodFrames", Value(config.periodFrames)}, {"requestedPeriods", Value(config.periods)},
        {"observedPeriodFrames", info.periodFrames ? Value(info.periodFrames) : Value{}},
        {"observedBufferFrames", info.bufferFrames ? Value(info.bufferFrames) : Value{}},
        {"alsaHardware", hw ? Value(Value::Object{{"card", Value(hw->card)}, {"device", Value(hw->device)},
            {"subdevice", Value(hw->subdevice)}}) : Value{}},
        {"usbId", final.usb.empty() ? Value{} : Value(final.usb)},
        {"alsaWriteEpipeEvents", beginCount && endCount && *endCount >= *beginCount
            ? Value(*endCount - *beginCount) : Value{}},
        {"alsaWriteEpipeTrace", std::move(writeTrace)},
        {"experimentalPulseRemainders", pulse ? Value(deferRemainders) : Value{}},
        {"periodFrames", Value(format.playbackPeriodFrames)}, {"periods", Value(format.playbackPeriods)},
        {"callbacks", Value(stats.callbacks)}, {"callbackOverruns", Value(stats.callbackOverruns)},
        {"maximumCallbackNs", Value(stats.maximumCallbackNanoseconds)},
        {"serverPlaybackUnderruns", pulse ? Value(observed) : Value{}},
        {"startupPlaybackUnderruns", pulse ? Value(stats.startupPlaybackUnderruns) : Value{}},
        {"underrunWindows", pulse ? Value(std::move(windows)) : Value{}}});
#else
    (void)probe;
    (void)options;
    throw std::runtime_error("Device mode requires CELL_SDK_AUDIO_DEVICE=ON");
#endif
}

Value event(const Event& e, bool paced) {
    const auto delta = [](std::int64_t a, std::int64_t b) { return a < 0 || b < a ? Value{} : Value(b - a); };
    return Value(Value::Object{{"firstFrame", Value(e.offset)}, {"frames", Value(e.count)},
        {"callbackFrames", Value(e.requested)}, {"startNs", Value(e.start)}, {"endNs", Value(e.end)},
        {"scheduledNs", paced ? Value(e.scheduled) : Value{}},
        {"cpuStart", e.before.cpu < 0 ? Value{} : Value(e.before.cpu)},
        {"cpuEnd", e.after.cpu < 0 ? Value{} : Value(e.after.cpu)},
        {"callerCpuNs", delta(e.before.threadNs, e.after.threadNs)},
        {"involuntarySwitches", delta(e.before.preemptions, e.after.preemptions)},
        {"voluntarySwitches", delta(e.before.voluntary, e.after.voluntary)},
        {"minorFaults", delta(e.before.minor, e.after.minor)}, {"majorFaults", delta(e.before.major, e.after.major)},
        {"parallelBatches", Value(e.batches)}, {"workerNodes", Value(e.workerNodes)}, {"slowJoins", Value(e.slowJoins)},
        {"joinWaitNs", Value(e.waitNs)}, {"deadlineFallbacks", Value(e.fallbacks)}});
}
} // namespace

int main(int argc, char** argv) try {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (argc == 3 && mode == "--list-outputs") {
#ifdef CELL_GRAPH_DEVICE
        listOutputs(backendFor(argv[2]));
        return 0;
#else
        throw std::runtime_error("Device mode requires CELL_SDK_AUDIO_DEVICE=ON");
#endif
    }
    if (argc < 5 ||
        (mode != "--paced" && mode != "--device" && mode != "--pulse" && mode != "--alsa"))
        throw std::invalid_argument("Usage: cell_graph_callback_probe --paced|--device|--pulse|--alsa project.cellgraph threads frames [reserve-us] "
                                    "[--min-frames N] [--output ID] [--periods N] [--exact-period] [--require-usb VID:PID] "
                                    "or --list-outputs --device|--pulse|--alsa");
    const auto threads = number(argv[3], 1, 64);
    const auto frames = number(argv[4], 16, 4096);
    std::optional<microseconds> reserve;
    int first = 5;
    if (first < argc && !std::string_view(argv[first]).starts_with("--"))
        reserve = microseconds(number(argv[first++], 0, 1000000));
    const auto options = parseOptions(mode, first, argc, argv);
    const auto project = cell::graph::openProject(cell::File(argv[2]));
    const auto& info = project.source->info();
    const auto flush = project.graph.renderFlushFrames();
    if (info.channels != 2 || info.frames <= 0 || info.frames > 4194304 ||
        info.frames + flush > std::min(4194304., info.sampleRate * 30))
        throw std::invalid_argument("Probe needs stereo audio up to 30 seconds and 4194304 frames including flush");
    const auto total = static_cast<unsigned>(info.frames) + flush;
    const bool paced = mode == "--paced";
    if (paced && total > frames * 65536u) throw std::invalid_argument("Probe exceeds 65536 callbacks");
    cell::AudioBuffer<float> buffer(2, total);
    auto audio = buffer.block();
    audio.clear();
    if (!project.source->read(audio.channels, 2, 0, static_cast<int>(info.frames), {}))
        throw std::runtime_error("Could not preload project audio");
    Probe probe(project.graph, audio, threads, frames, options.minimum, reserve);
    cell::json::Value device;
    if (paced) probe.paced();
    else device = deviceRun(probe, options);
    if (probe.failed || probe.cursor != total)
        throw std::runtime_error("Graph processing failed or trace exceeded 65536 callbacks");
    cell::Sha256 digest;
    for (unsigned c = 0; c < 2; ++c)
        digest.update(std::as_bytes(std::span(audio.channel(c), total)));
    using cell::json::Value;
    const auto meta = Value(Value::Object{{"schema", Value("cell.graph-callback-trace.v1")},
        {"device", std::move(device)}, {"sampleRate", Value(probe.rate)}, {"frames", Value(total)},
        {"blockFrames", Value(frames)}, {"threads", Value(threads)}, {"minFrames", Value(options.minimum)},
        {"reserveUs", reserve ? Value(reserve->count()) : Value{}}, {"planarSha256", Value(digest.hex())}});
    std::cout << "{\"run\":" << cell::json::write(meta) << ",\"events\":[";
    for (unsigned i = 0; i < probe.used; ++i)
        std::cout << (i ? ",\n" : "") << cell::json::write(event(probe.trace[i], paced));
    std::cout << "]}\n";
    return std::cout ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
