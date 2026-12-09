// SPDX-License-Identifier: Apache-2.0
#pragma once
// Hosting other plug-ins inside a Cell product or app: scanning, loading,
// parameters, state, real-time processing and editors. CLAP is supported;
// the interface is format-neutral so VST3 can follow.
//
// Threads, as in the plug-in formats themselves:
//  - main thread: everything except process(); create, activate, state,
//    parameters, editors and idle() run on the thread that loaded the plug-in.
//  - audio thread: process() only. It never allocates or locks.
// Call idle() regularly on the main thread (30-60 times a second): it runs
// the plug-in's main-thread callbacks and timers and collects its changes.
#include <cell/audio.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cell::hosting {

enum class PluginFormat { clap };

struct PluginDescription {
    PluginFormat format = PluginFormat::clap;
    std::filesystem::path file;
    std::string id, name, vendor, version, description, url;
    std::vector<std::string> features;  // CLAP feature strings ("audio-effect", "instrument", ...)
    bool hasFeature(std::string_view feature) const {
        for (const auto& f : features) if (f == feature) return true;
        return false;
    }
};

// CLAP_PATH entries, then the platform's standard folders.
std::vector<std::filesystem::path> defaultSearchPaths(PluginFormat = PluginFormat::clap);
// The plug-ins one file provides. The file is loaded and its entry point
// initialised, but no plug-in is created. Problems go to `error`.
std::vector<PluginDescription> describe(const std::filesystem::path& file, std::string* error = nullptr);
// Every plug-in in the folders (searched recursively). Files that fail to
// load are skipped, with one line each in `problems`.
std::vector<PluginDescription> scan(std::span<const std::filesystem::path> folders, std::vector<std::string>* problems = nullptr);

struct HostedParameter {
    std::uint32_t id{};
    std::string name, module;
    double minimum{}, maximum{}, defaultValue{};
    bool stepped{}, automatable{}, readOnly{}, hidden{};
};

struct EditorSize { std::uint32_t width{}, height{}; };

class HostedPlugin {
public:
    // Main thread. Creates the plug-in `id` from `file` (the first plug-in
    // in the file when `id` is empty).
    static std::unique_ptr<HostedPlugin> load(const std::filesystem::path& file, std::string_view id, std::string& error);
    ~HostedPlugin();
    HostedPlugin(const HostedPlugin&) = delete;
    HostedPlugin& operator=(const HostedPlugin&) = delete;

    const PluginDescription& description() const noexcept;
    // Channels of the main audio input and output (0 when there is none).
    unsigned inputChannels() const noexcept;
    unsigned outputChannels() const noexcept;

    // --- main thread -------------------------------------------------------
    bool activate(double sampleRate, std::uint32_t minimumFrames, std::uint32_t maximumFrames);
    void deactivate();
    bool active() const noexcept;
    std::uint32_t latency() const;  // samples
    std::uint32_t tail() const;     // samples; UINT32_MAX means infinite

    std::span<const HostedParameter> parameters() const noexcept;
    double value(std::uint32_t id) const;
    std::string valueText(std::uint32_t id, double value) const;
    // Changes a parameter. While processing, the change reaches the plug-in
    // at the start of the next process() call; otherwise at once.
    void setValue(std::uint32_t id, double value);
    // Parameter changes the plug-in reported (its editor, its own automation)
    // since the last call, in order.
    std::vector<std::pair<std::uint32_t, double>> takeParameterChanges();

    std::vector<std::byte> saveState();
    bool loadState(std::span<const std::byte>);
    // True once after the plug-in said its state changed (a host marks the
    // project dirty).
    bool takeStateDirty();

    // Runs requested main-thread work: callbacks, timers, parameter flushes,
    // rescans, latency changes and restarts.
    void idle();

    // --- editor (main thread) ------------------------------------------------
    bool hasEditor() const;
    // Embeds the plug-in's editor in `parent` (an X11 window, HWND or
    // NSView) at `scale`, and returns its size.
    bool openEditor(std::uintptr_t parent, double scale, EditorSize& size);
    void closeEditor();
    bool editorOpen() const noexcept;
    // The editor asked to be resized: returns true once with the new size.
    bool takeEditorResize(EditorSize& size);
    // The host resized the editor's area; returns the size the editor took.
    EditorSize resizeEditor(EditorSize wanted);

    // --- audio thread ------------------------------------------------------------
    // Processes one block. `inputs` and `outputs` hold inputChannels() and
    // outputChannels() pointers; they may point to the same buffers. MIDI
    // events must be in frame order. Returns false (and silences the outputs)
    // when the plug-in is not active or reports an error.
    bool process(const float* const* inputs, float* const* outputs, std::uint32_t frames,
                 std::span<const MidiEvent> midi = {}, const Transport* transport = nullptr) noexcept;
    // MIDI the plug-in produced in the last process() call (3-byte messages).
    std::span<const MidiEvent> outputMidi() const noexcept;

    struct Impl;
private:
    explicit HostedPlugin(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

} // namespace cell::hosting
