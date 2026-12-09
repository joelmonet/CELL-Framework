// SPDX-License-Identifier: Apache-2.0
#pragma once
// DSP hot reload for development builds: the product's Processor lives in a
// shared library that can be rebuilt while the host keeps running. When the
// file changes, a watcher thread copies it to a fresh path, loads it, creates
// and prepares the new processor, and the audio thread switches to it at the
// start of the next block, with one atomic exchange (no allocation or lock
// on the audio thread).
//
// Host-owned state carries over: parameters live in the Engine's bank, so
// values, automation and the editor are untouched. Processor-internal state
// (filter memories, delay lines) starts fresh, as after reset().
//
// The DSP library:
//     struct MyProcessor final : cell::Processor { ... };
//     CELL_HOT_RELOAD_EXPORT(MyProcessor)
// The product (development builds):
//     std::unique_ptr<cell::Processor> cell::plugin::createProcessor() {
//         return std::make_unique<cell::HotReloadProcessor>(CELL_HOT_RELOAD_LIBRARY);
//     }
// cell_add_hot_reload() in CMake defines CELL_HOT_RELOAD_LIBRARY. Ship
// release builds with the processor linked in directly.
#include <cell/plugin.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace cell {

// Changes when the processor interface or the types it passes change; the
// library and the host must agree.
inline constexpr std::uint64_t hotReloadAbi() noexcept {
    return (std::uint64_t(1) << 56) ^ (std::uint64_t(sizeof(ProcessSpec)) << 44) ^ (std::uint64_t(sizeof(Transport)) << 32) ^
           (std::uint64_t(sizeof(MidiEvent)) << 20) ^ (std::uint64_t(sizeof(ParameterEvent)) << 8) ^ std::uint64_t(sizeof(AudioBlock<float>));
}

class HotReloadProcessor final : public Processor {
public:
    struct Options {
        std::chrono::milliseconds pollInterval{250};
        // Used until the library first loads (default: pass audio through).
        std::unique_ptr<Processor> fallback;
    };
    explicit HotReloadProcessor(std::filesystem::path library);
    HotReloadProcessor(std::filesystem::path library, Options options);
    ~HotReloadProcessor() override;

    // Any thread. Generation counts processors the audio thread switched to
    // (1 after the first load); loads counts libraries loaded.
    std::uint64_t generation() const noexcept;
    std::uint64_t loads() const noexcept;
    std::string lastError() const;
    // Checks the library now instead of waiting for the next poll; returns
    // true when a new processor was loaded (it is swapped in by the audio
    // thread, or by prepare()/reset() when nothing is processing).
    bool reloadNow();

    void attachParameters(const ParameterBank&) override;
    void attachParameterOutput(ParameterOutput*) override;
    void initializeParameters(ParameterBank&) override;
    void parameterChanged(ParamId, double) noexcept override;
    void parameterGesture(ParamId, EditType) noexcept override;
    void prepare(const ProcessSpec&) override;
    void reset() noexcept override;
    void process(AudioBlock<float>, const ParameterBank&, const Transport&, std::span<const MidiEvent>) noexcept override;
    void processSidechain(AudioBlock<float>, const ParameterBank&, const Transport&, std::span<const MidiEvent>, AudioBlock<float>) noexcept override;
    bool routesMidi() const noexcept override;
    void processMidi(AudioBlock<float>, const ParameterBank&, const Transport&, std::span<const MidiEvent>, AudioBlock<float>,
                     midi::Output&) noexcept override;
    std::uint32_t latency() const noexcept override;
    std::uint32_t tail() const noexcept override;

    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

} // namespace cell

#if defined(_WIN32)
#define CELL_HOT_RELOAD_VISIBLE __declspec(dllexport)
#else
#define CELL_HOT_RELOAD_VISIBLE __attribute__((visibility("default")))
#endif
// Exports `Type` (default-constructible cell::Processor) from a DSP library.
#define CELL_HOT_RELOAD_EXPORT(Type)                                                                          \
    extern "C" CELL_HOT_RELOAD_VISIBLE std::uint64_t cell_hot_reload_abi() { return ::cell::hotReloadAbi(); } \
    extern "C" CELL_HOT_RELOAD_VISIBLE ::cell::Processor* cell_hot_reload_create() { return new Type(); }     \
    extern "C" CELL_HOT_RELOAD_VISIBLE void cell_hot_reload_destroy(::cell::Processor* p) { delete p; }
