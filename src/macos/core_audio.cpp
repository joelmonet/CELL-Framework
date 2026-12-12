// SPDX-License-Identifier: Apache-2.0
#include <cell/macos_io.hpp>
#include "io_abi.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <thread>

namespace cell::audio {
namespace {
using namespace macos;

std::span<const macos::AudioBuffer> buffers(const BufferList* list) noexcept {
    if (!list || list->count > 64) return {};
    return {reinterpret_cast<const macos::AudioBuffer*>(
        reinterpret_cast<const std::byte*>(list) + offsetof(BufferList, buffers)), list->count};
}

void silence(std::span<const macos::AudioBuffer> list) noexcept {
    for (const auto& buffer : list)
        if (buffer.data && buffer.bytes) std::memset(buffer.data, 0, buffer.bytes);
}

struct Layout { unsigned frames{}, channels{}; };

Layout layout(std::span<const macos::AudioBuffer> list) noexcept {
    Layout result;
    for (const auto& buffer : list) {
        if (!buffer.data || !buffer.bytes) {
            if (buffer.channels) return {};
            continue;
        }
        if (!buffer.channels || buffer.channels > 64 || result.channels + buffer.channels > 64)
            return {};
        const auto stride = buffer.channels * sizeof(float);
        const auto frames = static_cast<unsigned>(buffer.bytes / stride);
        if (buffer.bytes % stride || (result.frames && frames != result.frames)) return {};
        result.frames = frames;
        result.channels += buffer.channels;
    }
    return result;
}

void interleave(std::span<const macos::AudioBuffer> list, float* samples,
                unsigned frames, unsigned channels) noexcept {
    unsigned offset{};
    for (const auto& buffer : list) {
        if (!buffer.data || !buffer.bytes) continue;
        const auto count = std::min(channels - offset, buffer.channels);
        const auto* input = static_cast<const float*>(buffer.data);
        for (unsigned frame = 0; frame < frames; ++frame)
            std::copy_n(input + frame * buffer.channels, count, samples + frame * channels + offset);
        offset += count;
        if (offset == channels) break;
    }
}

void scatter(std::span<const macos::AudioBuffer> list, const float* samples,
             unsigned frames, unsigned channels) noexcept {
    unsigned offset{};
    for (const auto& buffer : list) {
        if (!buffer.data || !buffer.bytes) continue;
        const auto count = std::min(channels - offset, buffer.channels);
        auto* output = static_cast<float*>(buffer.data);
        for (unsigned frame = 0; frame < frames; ++frame) {
            auto* row = output + frame * buffer.channels;
            std::copy_n(samples + frame * channels + offset, count, row);
            std::fill(row + count, row + buffer.channels, 0.0f);
        }
        offset += count;
    }
}
}

struct CoreAudioDevice::Impl {
    DynamicLibrary library;
    Audio::Get get{};
    Audio::Size size{};
    Audio::Create create{};
    Audio::Transport begin{}, end{}, destroy{};
    UInt device{};
    Audio::Callback proc{};
    audio::Callback callback{};
    void* owner{};
    DeviceFormat format{};
    unsigned capacity{};
    std::vector<float> inputStorage, outputStorage;
    bool started{};
    std::atomic<bool> running{}, interrupted{};
    std::atomic<unsigned> active{};
    std::atomic<std::uint64_t> callbacks{}, frames{}, missing{};

    Impl() {
        if (!library.open("/System/Library/Frameworks/CoreAudio.framework/CoreAudio"))
            throw std::runtime_error("Could not open Core Audio");
        get = load<Audio::Get>(library, "AudioObjectGetPropertyData");
        size = load<Audio::Size>(library, "AudioObjectGetPropertyDataSize");
        create = load<Audio::Create>(library, "AudioDeviceCreateIOProcID");
        begin = load<Audio::Transport>(library, "AudioDeviceStart");
        end = load<Audio::Transport>(library, "AudioDeviceStop");
        destroy = load<Audio::Transport>(library, "AudioDeviceDestroyIOProcID");
    }

    template <class Value>
    Value property(UInt object, Address address, const char* operation) const {
        Value value{};
        UInt bytes = sizeof(value);
        check(get(object, &address, 0, nullptr, &bytes, &value), operation);
        if (bytes != sizeof(value)) throw std::runtime_error(std::string(operation) + ": unexpected size");
        return value;
    }

    void requireFloatStreams(UInt object, UInt scope, unsigned channels, double rate) const {
        if (!channels) return;
        const Address address{streams, scope, 0};
        UInt bytes{};
        check(size(object, &address, 0, nullptr, &bytes), "Query Core Audio streams");
        if (bytes % sizeof(UInt) || !bytes || bytes / sizeof(UInt) > 64)
            throw std::runtime_error("The selected Core Audio direction has no usable streams");
        std::vector<UInt> ids(bytes / sizeof(UInt));
        const auto requested = bytes;
        check(get(object, &address, 0, nullptr, &bytes, ids.data()), "Read Core Audio streams");
        if (bytes != requested) throw std::runtime_error("Core Audio streams changed during open");

        unsigned available = 0;
        for (const auto stream : ids) {
            const auto f = property<StreamFormat>(stream, {virtualFormat, global, 0}, "Read Core Audio stream format");
            const auto stride = (f.flags & nonInterleaved ? 1u : f.channels) * sizeof(float);
            if (!f.channels || f.channels > 64 || available + f.channels > 64 ||
                f.format != linearPcm || !(f.flags & floatFlag) || (f.flags & bigEndian) ||
                f.sampleBits != 32 || f.packetFrames != 1 || f.frameBytes != stride ||
                f.packetBytes != f.frameBytes || f.rate != rate)
                throw std::runtime_error("Core Audio stream requires native-rate float32 PCM");
            available += f.channels;
        }
        if (channels > available) throw std::runtime_error("The Core Audio device has too few channels");
    }

    static Status process(UInt, const TimeStamp*, const BufferList* inputBuffers, const TimeStamp*,
                          BufferList* outputBuffers, const TimeStamp*, void* context) noexcept {
        auto& self = *static_cast<Impl*>(context);
        // Entry and stop are sequenced even if the driver fails to join I/O.
        struct Active {
            std::atomic<unsigned>& count;
            explicit Active(std::atomic<unsigned>& count) : count(count) { count.fetch_add(1); }
            ~Active() { count.fetch_sub(1); }
        } active(self.active);
        const auto out = buffers(outputBuffers);
        if (!self.running.load()) {
            silence(out);
            return 0;
        }

        const auto in = buffers(inputBuffers);
        const auto inLayout = layout(in);
        const auto outLayout = layout(out);
        const auto outputs = self.format.outputChannels;
        const auto inputs = self.format.inputChannels;
        if (!outputs) silence(out);
        const unsigned count = outputs ? outLayout.frames : inLayout.frames;
        if (!count || count > self.capacity || (outputs && outLayout.channels < outputs)) {
            silence(out);
            self.interrupted.store(true, std::memory_order_relaxed);
            return 0;
        }

        const float* inputSamples = nullptr;
        if (inputs) {
            if (inLayout.frames == count && inLayout.channels >= inputs) {
                if (in.size() == 1 && in.front().channels == inputs) {
                    inputSamples = static_cast<const float*>(in.front().data);
                } else {
                    interleave(in, self.inputStorage.data(), count, inputs);
                    inputSamples = self.inputStorage.data();
                }
            } else {
                self.missing.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (!outputs && !inputSamples) return 0;

        float* outputSamples = nullptr;
        const bool direct = outputs && out.size() == 1 && out.front().channels == outputs;
        if (outputs) outputSamples = direct ? static_cast<float*>(out.front().data) : self.outputStorage.data();
        self.callback(self.owner, outputSamples, inputSamples, count);
        if (outputs && !direct) scatter(out, outputSamples, count, outputs);
        self.frames.fetch_add(count, std::memory_order_relaxed);
        self.callbacks.fetch_add(1, std::memory_order_release);
        return 0;
    }
};

CoreAudioDevice::CoreAudioDevice() : impl_(std::make_unique<Impl>()) {}
CoreAudioDevice::~CoreAudioDevice() {
    close();
    // A driver that refuses to unregister may still call into this context.
    // Retain its disabled storage and library until the process exits.
    if (impl_->proc) (void) impl_.release();
}

std::uint32_t CoreAudioDevice::defaultDevice(bool capture) const {
    return impl_->property<UInt>(systemObject, {capture ? defaultInput : defaultOutput, global, 0},
                                capture ? "Find default Core Audio input" : "Find default Core Audio output");
}

std::uint32_t CoreAudioDevice::deviceForUid(std::string_view uid) const {
    if (uid.empty() || uid.find('\0') != uid.npos) return 0;
    DynamicLibrary foundation;
    if (!foundation.open("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"))
        throw std::runtime_error("Could not open Core Foundation");
    const auto create = load<CreateString>(foundation, "CFStringCreateWithCString");
    const auto release = load<Release>(foundation, "CFRelease");
    const std::unique_ptr<const __CFString, Release> text(create(nullptr, std::string(uid).c_str(), utf8), release);
    if (!text) throw std::invalid_argument("Invalid Core Audio device UID");

    const Address address{translateUid, global, 0};
    const auto key = text.get();
    UInt result{}, bytes = sizeof(result);
    check(impl_->get(systemObject, &address, sizeof(key), &key, &bytes, &result), "Translate Core Audio device UID");
    if (bytes != sizeof(result)) throw std::runtime_error("Unexpected Core Audio device ID size");
    return result;
}

DeviceFormat CoreAudioDevice::open(std::uint32_t device, unsigned inputs, unsigned outputs,
                                  Callback callback, void* owner) {
    if ((!inputs && !outputs) || inputs > 64 || outputs > 64 || !callback)
        throw std::invalid_argument("Specify a Core Audio callback and 1 to 64 channels per active direction");
    close();
    auto& p = *impl_;
    if (p.proc) throw std::runtime_error("The prior Core Audio callback is still registered");
    if (!device) {
        device = defaultDevice(inputs != 0);
        if (inputs && outputs && device != defaultDevice(false))
            throw std::runtime_error("Core Audio duplex requires one device for both directions");
    }
    if (!device) throw std::runtime_error("No Core Audio device for the selected direction");
    const auto rate = p.property<double>(device, {nominalRate, global, 0}, "Read Core Audio sample rate");
    const auto period = p.property<UInt>(device, {bufferFrames, global, 0}, "Read Core Audio buffer size");
    if (!std::isfinite(rate) || rate < 1 || rate > std::numeric_limits<unsigned>::max() ||
        std::trunc(rate) != rate || !period || period > 65536)
        throw std::runtime_error("Unsupported Core Audio sample rate or buffer size");
    p.requireFloatStreams(device, input, inputs, rate);
    p.requireFloatStreams(device, output, outputs, rate);

    p.capacity = std::max(period, 4096u);
    p.inputStorage.resize(std::size_t(p.capacity) * inputs);
    p.outputStorage.resize(std::size_t(p.capacity) * outputs);
    p.format = {Backend::coreAudio, static_cast<unsigned>(rate), inputs, outputs, period,
                inputs ? period : 0u, inputs ? 1u : 0u, outputs ? period : 0u, outputs ? 1u : 0u};
    p.callback = callback;
    p.owner = owner;
    p.callbacks = 0;
    p.frames = 0;
    p.missing = 0;
    p.interrupted = false;
    Audio::Callback proc{};
    check(p.create(device, &Impl::process, &p, &proc), "Register Core Audio I/O callback");
    p.device = device;
    p.proc = proc;
    return p.format;
}

void CoreAudioDevice::start() {
    auto& p = *impl_;
    if (!p.proc) throw std::logic_error("Open the Core Audio device before starting");
    if (p.started) return;
    p.running.store(true, std::memory_order_release);
    const auto status = p.begin(p.device, p.proc);
    if (status) p.running.store(false, std::memory_order_release);
    check(status, "Start Core Audio device");
    p.started = true;
}

void CoreAudioDevice::stop() noexcept {
    auto& p = *impl_;
    p.running = false;
    if (p.started) {
        const auto status = p.end(p.device, p.proc);
        p.started = status != 0;
        if (status) {
            p.interrupted.store(true, std::memory_order_relaxed);
            while (p.active.load()) std::this_thread::yield();
        }
    }
}

void CoreAudioDevice::close() noexcept {
    stop();
    auto& p = *impl_;
    if (p.proc) {
        if (p.destroy(p.device, p.proc)) {
            p.interrupted.store(true, std::memory_order_relaxed);
            return;
        }
        p.proc = nullptr;
        p.started = false;
    }
}

DeviceStats CoreAudioDevice::stats() const noexcept {
    const auto& p = *impl_;
    DeviceStats result;
    result.callbacks = p.callbacks.load(std::memory_order_acquire);
    result.frames = p.frames.load(std::memory_order_relaxed);
    result.missingInputCallbacks = p.missing.load(std::memory_order_relaxed);
    result.running = p.running.load(std::memory_order_relaxed);
    result.interrupted = p.interrupted.load(std::memory_order_relaxed);
    return result;
}

}
