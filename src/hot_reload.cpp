// Original Cell Framework implementation; see LICENSE.
#include <cell/hot_reload.hpp>
#include <cell/dynamic_library.hpp>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace cell {
namespace {
// Passes audio through until the library loads.
struct Passthrough final : Processor {
    void prepare(const ProcessSpec&) override {}
    void reset() noexcept override {}
    void process(AudioBlock<float>, const ParameterBank&, const Transport&, std::span<const MidiEvent>) noexcept override {}
};
} // namespace

struct HotReloadProcessor::Impl {
    // One loaded copy of the library and the processor it made.
    struct Loaded {
        DynamicLibrary library;
        std::filesystem::path copy;
        void (*destroy)(Processor*){};
        Processor* processor{};
        ~Loaded() {
            if (processor && destroy) destroy(processor);
            library.close();
            std::error_code ec;
            if (!copy.empty()) std::filesystem::remove(copy, ec);
        }
    };

    std::filesystem::path library;
    Options options;
    std::unique_ptr<Processor> fallback;
    std::atomic<Processor*> current{nullptr};
    std::atomic<Loaded*> pending{nullptr};
    std::atomic<std::uint64_t> swaps{0}, loadCount{0};

    // Main / watcher thread state.
    mutable std::mutex mutex;
    std::deque<std::unique_ptr<Loaded>> kept;  // live and recently retired libraries
    std::string error;
    const ParameterBank* bank{};
    ParameterOutput* output{};
    ProcessSpec spec;
    bool prepared{};
    struct Signature {
        std::filesystem::file_time_type time{};
        std::uintmax_t size{};
        bool operator==(const Signature&) const = default;
    };
    Signature loadedSignature, observed;
    std::uint64_t copies{};

    std::thread watcher;
    std::condition_variable wake;
    bool stopping{};

    // Audio thread (or a main-thread call serialized with processing).
    Processor& active() noexcept {
        if (auto* next = pending.exchange(nullptr, std::memory_order_acq_rel)) {
            current.store(next->processor, std::memory_order_release);
            swaps.fetch_add(1, std::memory_order_relaxed);
        }
        return *current.load(std::memory_order_acquire);
    }

    // Loads the library when it differs from the one last loaded and has
    // looked the same for one poll interval (a linker may still be writing).
    // Watcher or main thread; never the audio thread.
    bool check(bool force) {
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(library, ec);
        const auto size = ec ? 0 : std::filesystem::file_size(library, ec);
        std::unique_lock lock(mutex);
        if (ec) { error = "cannot read " + library.string(); return false; }
        const Signature now{time, size};
        if (!force) {
            const bool changed = !(now == loadedSignature);
            const bool settled = now == observed;
            observed = now;
            if (!changed || !settled) return false;
        }
        observed = now;
        lock.unlock();
        if (!load()) {
            lock.lock();
            loadedSignature = now;  // do not retry a broken file until it changes
            return false;
        }
        lock.lock();
        loadedSignature = now;
        return true;
    }

    bool load() {
        auto loaded = std::make_unique<Loaded>();
        std::uint64_t index;
        { std::lock_guard lock(mutex); index = ++copies; }
        // A fresh path for every load: the loader would return the cached
        // copy for the same path, and Windows keeps a loaded file locked.
        auto name = library.stem().string() + "-hot-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "-" + std::to_string(index) +
                    library.extension().string();
        loaded->copy = std::filesystem::temp_directory_path() / name;
        std::error_code ec;
        std::filesystem::copy_file(library, loaded->copy, std::filesystem::copy_options::overwrite_existing, ec);
        const auto fail = [&](std::string why) {
            std::lock_guard lock(mutex);
            error = std::move(why);
            return false;
        };
        if (ec) return fail("cannot copy " + library.string() + ": " + ec.message());
        if (!loaded->library.open(Text(loaded->copy.string()))) return fail("cannot load " + library.string());
        const auto abi = reinterpret_cast<std::uint64_t (*)()>(loaded->library.getFunction("cell_hot_reload_abi"));
        const auto create = reinterpret_cast<Processor* (*)()>(loaded->library.getFunction("cell_hot_reload_create"));
        loaded->destroy = reinterpret_cast<void (*)(Processor*)>(loaded->library.getFunction("cell_hot_reload_destroy"));
        if (!abi || !create || !loaded->destroy) return fail(library.string() + " does not use CELL_HOT_RELOAD_EXPORT");
        if (abi() != hotReloadAbi()) return fail(library.string() + " was built against different Cell headers");
        try {
            loaded->processor = create();
        } catch (...) {
            return fail("the processor's constructor threw");
        }
        if (!loaded->processor) return fail("the library returned no processor");
        const ParameterBank* b;
        ParameterOutput* o;
        ProcessSpec s;
        bool p;
        { std::lock_guard lock(mutex); b = bank; o = output; s = spec; p = prepared; }
        try {
            if (b) loaded->processor->attachParameters(*b);
            if (o) loaded->processor->attachParameterOutput(o);
            if (p) loaded->processor->prepare(s);
        } catch (...) {
            return fail("the new processor failed to prepare");
        }
        // Publish. An unconsumed earlier load is replaced and dropped.
        Loaded* raw = loaded.get();
        std::lock_guard lock(mutex);
        kept.push_back(std::move(loaded));
        Loaded* replaced = pending.exchange(raw, std::memory_order_acq_rel);
        if (replaced)
            for (auto it = kept.begin(); it != kept.end(); ++it)
                if (it->get() == replaced) { kept.erase(it); break; }
        // Keep the live library and a few retired ones: a main-thread call
        // may still be inside one that was just swapped out.
        while (kept.size() > 4) kept.pop_front();
        error.clear();
        loadCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void watch() {
        std::unique_lock lock(mutex);
        while (!stopping) {
            wake.wait_for(lock, options.pollInterval, [&] { return stopping; });
            if (stopping) break;
            lock.unlock();
            check(false);
            lock.lock();
        }
    }
};

HotReloadProcessor::HotReloadProcessor(std::filesystem::path library) : HotReloadProcessor(std::move(library), Options{}) {}

HotReloadProcessor::HotReloadProcessor(std::filesystem::path library, Options options) : impl_(std::make_unique<Impl>()) {
    auto& p = *impl_;
    p.library = std::move(library);
    p.fallback = options.fallback ? std::move(options.fallback) : std::make_unique<Passthrough>();
    p.options = std::move(options);
    p.current.store(p.fallback.get());
    // The first load happens now, so the product starts with its own DSP.
    p.check(true);
    p.active();
    p.watcher = std::thread([&p] { p.watch(); });
}

HotReloadProcessor::~HotReloadProcessor() {
    auto& p = *impl_;
    { std::lock_guard lock(p.mutex); p.stopping = true; }
    p.wake.notify_all();
    if (p.watcher.joinable()) p.watcher.join();
    p.current.store(nullptr);
    p.pending.store(nullptr);
    p.kept.clear();
}

std::uint64_t HotReloadProcessor::generation() const noexcept { return impl_->swaps.load(); }
std::uint64_t HotReloadProcessor::loads() const noexcept { return impl_->loadCount.load(); }
std::string HotReloadProcessor::lastError() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->error;
}
bool HotReloadProcessor::reloadNow() { return impl_->check(true); }

void HotReloadProcessor::attachParameters(const ParameterBank& bank) {
    { std::lock_guard lock(impl_->mutex); impl_->bank = &bank; }
    impl_->current.load()->attachParameters(bank);
    if (auto* next = impl_->pending.load()) next->processor->attachParameters(bank);
}
void HotReloadProcessor::attachParameterOutput(ParameterOutput* output) {
    { std::lock_guard lock(impl_->mutex); impl_->output = output; }
    impl_->current.load()->attachParameterOutput(output);
}
void HotReloadProcessor::initializeParameters(ParameterBank& bank) { impl_->current.load()->initializeParameters(bank); }
void HotReloadProcessor::parameterChanged(ParamId id, double value) noexcept { impl_->active().parameterChanged(id, value); }
void HotReloadProcessor::parameterGesture(ParamId id, EditType type) noexcept { impl_->active().parameterGesture(id, type); }

void HotReloadProcessor::prepare(const ProcessSpec& spec) {
    { std::lock_guard lock(impl_->mutex); impl_->spec = spec; impl_->prepared = true; }
    // Serialized with processing, so a waiting processor may be swapped in.
    // A processor loaded before this call was prepared with the old spec.
    impl_->active().prepare(spec);
}
void HotReloadProcessor::reset() noexcept { impl_->active().reset(); }

void HotReloadProcessor::process(AudioBlock<float> block, const ParameterBank& bank, const Transport& transport, std::span<const MidiEvent> midi) noexcept {
    impl_->active().process(block, bank, transport, midi);
}
void HotReloadProcessor::processSidechain(AudioBlock<float> block, const ParameterBank& bank, const Transport& transport, std::span<const MidiEvent> midi,
                                          AudioBlock<float> side) noexcept {
    impl_->active().processSidechain(block, bank, transport, midi, side);
}
bool HotReloadProcessor::routesMidi() const noexcept { return impl_->current.load()->routesMidi(); }
void HotReloadProcessor::processMidi(AudioBlock<float> block, const ParameterBank& bank, const Transport& transport, std::span<const MidiEvent> input,
                                     AudioBlock<float> side, midi::Output& output) noexcept {
    impl_->active().processMidi(block, bank, transport, input, side, output);
}
std::uint32_t HotReloadProcessor::latency() const noexcept { return impl_->current.load()->latency(); }
std::uint32_t HotReloadProcessor::tail() const noexcept { return impl_->current.load()->tail(); }

} // namespace cell
