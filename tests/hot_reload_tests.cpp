// Original Cell Framework implementation; see LICENSE.
// HotReloadProcessor: a DSP library is replaced on disk while an audio
// thread keeps processing through an Engine. Checks the swap, that host
// parameters carry over, that the audio thread never allocates, that broken
// and incompatible libraries are refused without disturbing the running
// DSP, and a rebuild storm under load.
#include <cell/hot_reload.hpp>
#include <cell/uuid.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
thread_local bool counting = false;
std::atomic<std::size_t> allocations{0};
} // namespace
void* operator new(std::size_t size) {
    if (counting) ++allocations;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace fs = std::filesystem;
using namespace std::chrono_literals;
namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
bool waitForReloadError(const cell::HotReloadProcessor& processor, std::string_view expected) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        if (processor.lastError().find(expected) != std::string::npos) return true;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

const cell::PluginDescriptor& descriptor() {
    static const std::array<cell::Parameter, 1> parameters{{{1, "trim", "Trim", "dB", -24, 24, 0, .01, 1}}};
    static const cell::PluginDescriptor d{"org.cell.tests.hot", "Hot Reload Test", "Cell", "0.1.0", 2, parameters, true};
    return d;
}
// Replaces the library as a build would: write a new file, then rename.
void install(const fs::path& from, const fs::path& to) {
    const auto temporary = to.string() + ".tmp";
    fs::copy_file(from, temporary, fs::copy_options::overwrite_existing);
    fs::rename(temporary, to);
    // A new modification time even when two builds land in the same tick.
    fs::last_write_time(to, fs::file_time_type::clock::now());
}

struct Audio {
    cell::Engine& engine;
    std::atomic<bool> stop{};
    std::atomic<float> last{};
    std::atomic<std::uint64_t> blocks{};
    std::vector<float> seen;  // distinct gains observed (audio thread only)
    std::thread thread;
    std::atomic<std::size_t> pendingTrim{0};
    std::atomic<double> trim{0};
    explicit Audio(cell::Engine& e) : engine(e) {
        seen.reserve(64);
        thread = std::thread([this] {
            std::vector<float> l(256), r(256);
            float* channels[]{l.data(), r.data()};
            cell::ParameterEvent event{0, 1, 0};
            while (!stop) {
                std::fill(l.begin(), l.end(), 1.f);
                std::fill(r.begin(), r.end(), 1.f);
                const bool sendTrim = pendingTrim.exchange(0) != 0;
                event.value = trim.load();
                counting = true;
                engine.process(cell::AudioBlock<float>{channels, 2, 256}, sendTrim ? std::span(&event, 1) : std::span<const cell::ParameterEvent>{});
                counting = false;
                last = l[255];
                if (seen.size() < seen.capacity() && (seen.empty() || std::abs(seen.back() - l[255]) > 1e-6f)) seen.push_back(l[255]);
                ++blocks;
                std::this_thread::sleep_for(1ms);
            }
        });
    }
    ~Audio() { stop = true; thread.join(); }
    bool waitFor(float gain, std::chrono::milliseconds limit = 3000ms) {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < end) {
            if (std::abs(last.load() - gain) < 1e-4f) return true;
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }
};
} // namespace

int main(int argc, char** argv) {
    try {
        need(argc == 5, "usage: cell_hot_reload_tests <half> <quarter> <bad-abi> <not-a-library>");
        const fs::path half = argv[1], quarter = argv[2], badAbi = argv[3], junk = argv[4];
        const auto dir = fs::temp_directory_path() / ("cell-hot-" + cell::Uuid{}.toString().toStdString());
        fs::create_directories(dir);
        const auto live = dir / half.filename();
        install(half, live);

        cell::HotReloadProcessor::Options options;
        options.pollInterval = 20ms;
        auto owned = std::make_unique<cell::HotReloadProcessor>(live, std::move(options));
        auto& hot = *owned;
        need(hot.generation() == 1 && hot.lastError().empty(), "the first load happens at construction: " + hot.lastError());
        cell::Engine engine(descriptor(), std::move(owned));
        engine.prepare(48000, 512, 2);
        {
            Audio audio(engine);
            need(audio.waitFor(.5f), "version A: gain 0.5");
            std::cout << "PASS load: the library's processor runs (gain 0.5)\n";

            install(quarter, live);
            need(audio.waitFor(.25f), "the rebuilt library is swapped in (gain 0.25)");
            need(hot.generation() == 2, "generation 2");
            std::cout << "PASS swap: a rebuilt library replaces the processor while audio runs\n";

            audio.trim = 6.020599913;  // +6 dB in the host's bank
            audio.pendingTrim = 1;
            need(audio.waitFor(.5f), "the trim parameter reaches the processor");
            install(half, live);
            need(audio.waitFor(1.f), "after a reload the host's +6 dB trim still applies (0.5 x 2)");
            std::cout << "PASS parameters: the host's bank carries over a reload\n";

            const auto generation = hot.generation();
            const auto loads = hot.loads();
            install(junk, live);
            const bool junkRefused = waitForReloadError(hot, "cannot load ");
            const auto junkError = hot.lastError();
            need(junkRefused, "a broken library is refused, observed error: '" + junkError + "'");
            install(badAbi, live);
            const bool abiRefused = waitForReloadError(hot, "different Cell headers");
            const auto abiError = hot.lastError();
            need(abiRefused, "an ABI mismatch is refused, observed error: '" + abiError + "'");
            need(hot.generation() == generation && hot.loads() == loads, "a rejected build is never published");
            need(std::abs(audio.last.load() - 1.f) < 1e-4f, "the running DSP is untouched");
            std::cout << "PASS refusal: '" << junkError << "' and '" << abiError << "'\n";

            install(quarter, live);
            need(audio.waitFor(.5f) && hot.lastError().empty(), "a good build after broken ones loads");
            // A storm of rebuilds while processing.
            for (int i = 0; i < 30; ++i) {
                install(i % 2 ? half : quarter, live);
                std::this_thread::sleep_for(std::chrono::milliseconds(15 + (i % 4) * 10));
            }
            install(quarter, live);
            need(audio.waitFor(.5f), "settles on the last build");
            need(allocations == 0, "the audio thread allocated " + std::to_string(allocations.load()) + " times");
            std::cout << "PASS storm: " << hot.loads() << " loads, " << hot.generation() << " swaps under load; the audio thread never allocated\n";
            audio.stop = true;
        }
        // Temporary copies are removed with the processor.
        engine.~Engine();
        new (&engine) cell::Engine(descriptor(), std::make_unique<cell::HotReloadProcessor>(live));
        std::size_t copies = 0;
        for (const auto& entry : fs::directory_iterator(fs::temp_directory_path()))
            if (entry.path().filename().string().find("-hot-") != std::string::npos && entry.path().filename().string().find(live.stem().string()) == 0) ++copies;
        need(copies <= 1, "old copies are cleaned up: " + std::to_string(copies));
        fs::remove_all(dir);
        std::cout << "PASS cleanup: temporary copies are removed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
