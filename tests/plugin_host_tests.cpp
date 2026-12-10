// Original Cell Framework implementation; see LICENSE.
// Cell::Hosting against a real CLAP plug-in built by Cell (the gain example):
// description and scanning, parameters, processing on a separate audio thread
// without allocation, parameter changes in and out of processing, state,
// shared modules and, with an X display, the plug-in's embedded editor.
#include <cell/plugin_host.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if defined(CELL_TEST_X11_EDITOR)
#include <X11/Xlib.h>
#endif

namespace {
thread_local bool countAllocations = false;
std::atomic<std::size_t> audioAllocations{0};
} // namespace

void* operator new(std::size_t size) {
    if (countAllocations) ++audioAllocations;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace host = cell::hosting;
namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

constexpr std::uint32_t frames = 256;

// Runs `blocks` blocks on a new thread, as an audio thread would, and
// returns the peak of the last block's left output.
float processOnAudioThread(host::HostedPlugin& plugin, int blocks, bool count) {
    float peak = 0;
    std::thread audio([&] {
        std::vector<float> l(frames), r(frames), ol(frames), orr(frames);
        const float* inputs[]{l.data(), r.data()};
        float* outputs[]{ol.data(), orr.data()};
        for (int b = 0; b < blocks; ++b) {
            for (std::uint32_t i = 0; i < frames; ++i) l[i] = r[i] = float(std::sin(2 * 3.14159265 * 440 * (b * frames + i) / 48000.));
            countAllocations = count && b > 0;  // the first call may start processing
            const bool ok = plugin.process(inputs, outputs, frames);
            countAllocations = false;
            need(ok, "process failed");
            if (b == blocks - 1) for (auto v : ol) peak = std::max(peak, std::abs(v));
        }
    });
    audio.join();
    return peak;
}
} // namespace

int main(int argc, char** argv) {
    try {
        need(argc == 2, "usage: cell_plugin_host_tests <plug-in.clap>");
        const std::filesystem::path file = argv[1];

        std::string error;
        const auto found = host::describe(file, &error);
        need(error.empty() && found.size() == 1, "describe: " + error);
        const auto& d = found[0];
        need(d.id == "com.example.cell.gain" && d.name == "Cell Gain Example" && d.vendor == "Cell SDK Example" && d.version == "0.1.0", "description fields: " + d.id + " " + d.name);
        need(d.hasFeature("audio-effect"), "features include audio-effect");
        const std::filesystem::path folders[]{file.parent_path()};
        std::vector<std::string> problems;
        const auto scanned = host::scan(folders, &problems);
        need(std::any_of(scanned.begin(), scanned.end(), [&](const auto& p) { return p.id == d.id; }), "scan finds the plug-in");
#if defined(_WIN32)
        need(_putenv_s("CLAP_PATH", "cell-test-clap-a;cell-test-clap-b") == 0, "set CLAP_PATH");
#else
        need(::setenv("CLAP_PATH", "cell-test-clap-a:cell-test-clap-b", 1) == 0, "set CLAP_PATH");
#endif
        const auto paths = host::defaultSearchPaths();
        need(paths.size() >= 2 && paths[0] == "cell-test-clap-a" && paths[1] == "cell-test-clap-b", "CLAP_PATH comes first");
        need(!host::HostedPlugin::load(file, "org.example.missing", error) && !error.empty(), "an unknown id is refused");
        std::cout << "PASS scanning: describe, scan and CLAP_PATH\n";

        auto plugin = host::HostedPlugin::load(file, "", error);
        need(plugin != nullptr, "load: " + error);
        need(plugin->inputChannels() == 2 && plugin->outputChannels() == 2, "stereo in and out");
        const auto params = plugin->parameters();
        need(params.size() == 1 && params[0].name == "Gain" && params[0].minimum == -60 && params[0].maximum == 12 && params[0].defaultValue == 0,
             "the gain parameter");
        const auto gain = params[0].id;
        need(plugin->valueText(gain, -6).find("-6") != std::string::npos, "value text: " + plugin->valueText(gain, -6));
        std::cout << "PASS parameters: " << params[0].name << " " << params[0].minimum << " to " << params[0].maximum << ", text '" << plugin->valueText(gain, -6) << "'\n";

        need(plugin->activate(48000, 1, 512), "activate");
        float peak = processOnAudioThread(*plugin, 8, true);
        need(std::abs(peak - 1) < 0.01, "unity gain passes the signal: " + std::to_string(peak));
        plugin->setValue(gain, -20 * std::log10(2.));  // while processing: queued for the audio thread
        peak = processOnAudioThread(*plugin, 12, true);
        need(std::abs(peak - .5) < 0.01, "-6 dB halves the signal: " + std::to_string(peak));
        need(std::abs(plugin->value(gain) + 6.0206) < 1e-3, "the plug-in reports the new value");
        need(audioAllocations == 0, "processing allocated " + std::to_string(audioAllocations.load()) + " times");
        plugin->takeParameterChanges();
        std::cout << "PASS processing: on a separate audio thread, parameter changes queued into process, no allocations\n";

        const auto state = plugin->saveState();
        need(!state.empty(), "state is saved");
        plugin->deactivate();  // the audio thread stopped; stop_processing runs here
        plugin->setValue(gain, 3);  // not processing: flushed at once
        need(std::abs(plugin->value(gain) - 3) < 1e-9, "a change while inactive reaches the plug-in at once");
        need(plugin->loadState(state) && std::abs(plugin->value(gain) + 6.0206) < 1e-3, "loading the state restores -6 dB");
        need(plugin->activate(44100, 32, 1024), "re-activate at another rate");
        peak = processOnAudioThread(*plugin, 4, false);
        need(std::abs(peak - .5) < 0.02, "still -6 dB after reactivation");
        std::cout << "PASS state: save, flush while inactive, load, reactivate\n";

        // Two instances share one module; either may go first.
        {
            auto second = host::HostedPlugin::load(file, d.id, error);
            need(second && second->activate(48000, 1, 512), "a second instance");
            plugin.reset();
            need(std::abs(processOnAudioThread(*second, 4, false) - 1) < 0.01, "the second instance outlives the first");
            plugin = std::move(second);
        }
        std::cout << "PASS modules: instances share the loaded file\n";

#if defined(CELL_TEST_X11_EDITOR)
        if (Display* display = std::getenv("DISPLAY") ? XOpenDisplay(nullptr) : nullptr) {
            need(plugin->hasEditor(), "the plug-in has an X11 editor");
            const auto parent = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 600, 400, 0, 0, 0);
            XMapWindow(display, parent);
            XSync(display, False);
            host::EditorSize size;
            need(plugin->openEditor(parent, 1, size), "open the editor");
            need(size.width >= 280 && size.height >= 260, "editor size " + std::to_string(size.width) + "x" + std::to_string(size.height));
            for (int i = 0; i < 20; ++i) { plugin->idle(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
            XSync(display, False);
            ::Window root{}, parentOut{}, *children{};
            unsigned count = 0;
            XQueryTree(display, parent, &root, &parentOut, &children, &count);
            if (children) XFree(children);
            need(count >= 1, "the editor is a child of the host window");
            const auto resized = plugin->resizeEditor({560, 380});
            need(resized.width > 0, "resize the editor");
            plugin->closeEditor();
            for (int i = 0; i < 5; ++i) plugin->idle();
            XSync(display, False);
            XQueryTree(display, parent, &root, &parentOut, &children, &count);
            if (children) XFree(children);
            need(count == 0 && !plugin->editorOpen(), "closing removes the editor");
            XDestroyWindow(display, parent);
            XCloseDisplay(display);
            std::cout << "PASS editor: embedded " << size.width << "x" << size.height << " in a host X11 window, timers run by idle(), resized to "
                      << resized.width << "x" << resized.height << ", closed\n";
        } else std::cout << "SKIP editor: no X display\n";
#endif
        plugin.reset();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
