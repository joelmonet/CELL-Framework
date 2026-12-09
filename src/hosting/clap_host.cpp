// Original Cell Framework implementation; see LICENSE.
// CLAP hosting for cell/plugin_host.hpp.
#include <cell/plugin_host.hpp>
#include <cell/dynamic_library.hpp>
#include <clap/clap.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

namespace cell::hosting {
namespace {

// One loaded .clap file, shared by every plug-in created from it. The entry
// point is initialised once and de-initialised with the last user.
struct Module {
    cell::DynamicLibrary library;
    const clap_plugin_entry_t* entry{};
    std::filesystem::path file;
    ~Module() { if (entry) entry->deinit(); }
};

std::shared_ptr<Module> openModule(const std::filesystem::path& file, std::string& error) {
    static std::mutex mutex;
    static std::map<std::filesystem::path, std::weak_ptr<Module>> modules;
    std::lock_guard lock(mutex);
    std::error_code ec;
    const auto key = std::filesystem::weakly_canonical(file, ec);
    if (auto existing = modules[key].lock()) return existing;
    auto module = std::make_shared<Module>();
    module->file = key;
    std::filesystem::path binary = key;
#if defined(__APPLE__)
    // A .clap on macOS is a bundle; the executable sits in Contents/MacOS.
    if (std::filesystem::is_directory(key)) binary = key / "Contents" / "MacOS" / key.stem();
#endif
    if (!module->library.open(cell::Text(binary.string()))) { error = "could not load " + binary.string(); return nullptr; }
    const auto* entry = static_cast<const clap_plugin_entry_t*>(module->library.getFunction("clap_entry"));
    if (!entry) { error = "no clap_entry in " + key.string(); return nullptr; }
    if (!clap_version_is_compatible(entry->clap_version)) { error = "incompatible CLAP version in " + key.string(); return nullptr; }
    if (!entry->init(key.string().c_str())) { error = "the CLAP entry refused to initialise"; return nullptr; }
    module->entry = entry;
    modules[key] = module;
    return module;
}

const clap_plugin_factory_t* factoryOf(const Module& module) {
    return static_cast<const clap_plugin_factory_t*>(module.entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
}

PluginDescription toDescription(const clap_plugin_descriptor_t& d, const std::filesystem::path& file) {
    PluginDescription out;
    out.format = PluginFormat::clap;
    out.file = file;
    out.id = d.id ? d.id : "";
    out.name = d.name ? d.name : "";
    out.vendor = d.vendor ? d.vendor : "";
    out.version = d.version ? d.version : "";
    out.description = d.description ? d.description : "";
    out.url = d.url ? d.url : "";
    for (const char* const* f = d.features; f && *f; ++f) out.features.emplace_back(*f);
    return out;
}

// A fixed-capacity single-producer, single-consumer queue. Neither side
// allocates or blocks; a full queue drops the newest item.
template <class T, std::size_t N> class Queue {
public:
    bool push(const T& value) noexcept {
        const auto head = head_.load(std::memory_order_relaxed), next = (head + 1) % N;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        items_[head] = value;
        head_.store(next, std::memory_order_release);
        return true;
    }
    bool pop(T& value) noexcept {
        const auto tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        value = items_[tail];
        tail_.store((tail + 1) % N, std::memory_order_release);
        return true;
    }
private:
    std::array<T, N> items_{};
    std::atomic<std::size_t> head_{0}, tail_{0};
};

struct Change { clap_id id{}; double value{}; };

const char* windowApi() {
#if defined(_WIN32)
    return CLAP_WINDOW_API_WIN32;
#elif defined(__APPLE__)
    return CLAP_WINDOW_API_COCOA;
#else
    return CLAP_WINDOW_API_X11;
#endif
}

thread_local const void* currentAudioPlugin = nullptr;
} // namespace

std::vector<std::filesystem::path> defaultSearchPaths(PluginFormat) {
    std::vector<std::filesystem::path> paths;
    if (const char* list = std::getenv("CLAP_PATH")) {
#if defined(_WIN32)
        constexpr char separator = ';';
#else
        constexpr char separator = ':';
#endif
        std::string_view rest(list);
        while (!rest.empty()) {
            const auto end = rest.find(separator);
            if (end != 0) paths.emplace_back(std::string(rest.substr(0, end)));
            if (end == std::string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
    }
#if defined(_WIN32)
    if (const char* common = std::getenv("COMMONPROGRAMFILES")) paths.emplace_back(std::filesystem::path(common) / "CLAP");
    if (const char* local = std::getenv("LOCALAPPDATA")) paths.emplace_back(std::filesystem::path(local) / "Programs" / "Common" / "CLAP");
#elif defined(__APPLE__)
    paths.emplace_back("/Library/Audio/Plug-Ins/CLAP");
    if (const char* home = std::getenv("HOME")) paths.emplace_back(std::filesystem::path(home) / "Library/Audio/Plug-Ins/CLAP");
#else
    if (const char* home = std::getenv("HOME")) paths.emplace_back(std::filesystem::path(home) / ".clap");
    paths.emplace_back("/usr/lib/clap");
    paths.emplace_back("/usr/local/lib/clap");
#endif
    return paths;
}

std::vector<PluginDescription> describe(const std::filesystem::path& file, std::string* error) {
    std::string problem;
    std::vector<PluginDescription> out;
    if (auto module = openModule(file, problem)) {
        if (const auto* factory = factoryOf(*module)) {
            for (std::uint32_t i = 0; i < factory->get_plugin_count(factory); ++i)
                if (const auto* d = factory->get_plugin_descriptor(factory, i); d && d->id) out.push_back(toDescription(*d, module->file));
        } else problem = "no plug-in factory";
    }
    if (error) *error = problem;
    return out;
}

std::vector<PluginDescription> scan(std::span<const std::filesystem::path> folders, std::vector<std::string>* problems) {
    std::vector<PluginDescription> out;
    for (const auto& folder : folders) {
        std::error_code ec;
        if (!std::filesystem::is_directory(folder, ec)) continue;
        for (auto it = std::filesystem::recursive_directory_iterator(folder, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (it->path().extension() != ".clap") continue;
#if defined(__APPLE__)
            it.disable_recursion_pending();  // bundles are files to the host
#endif
            std::string error;
            auto found = describe(it->path(), &error);
            if (!error.empty() && problems) problems->push_back(it->path().string() + ": " + error);
            out.insert(out.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------

struct HostedPlugin::Impl {
    std::shared_ptr<Module> module;
    PluginDescription description;
    const clap_plugin_t* plugin{};
    const std::thread::id mainThread = std::this_thread::get_id();
    // Extensions.
    const clap_plugin_params_t* params{};
    const clap_plugin_state_t* state{};
    const clap_plugin_latency_t* latencyExtension{};
    const clap_plugin_tail_t* tailExtension{};
    const clap_plugin_audio_ports_t* ports{};
    const clap_plugin_gui_t* gui{};
    const clap_plugin_timer_support_t* timerExtension{};
    // Configuration.
    std::vector<HostedParameter> parameterList;
    unsigned inputs{}, outputs{};
    bool isActive{};
    double rate{};
    std::uint32_t minFrames{}, maxFrames{};
    // Cross-thread flags.
    std::atomic<bool> processing{}, inProcess{}, restartRequested{}, callbackRequested{}, flushRequested{}, stateDirty{}, rescanRequested{};
    std::atomic<bool> editorResizeRequested{};
    std::atomic<std::uint32_t> resizeWidth{}, resizeHeight{};
    Queue<Change, 1024> toAudio, fromAudio;
    std::vector<std::pair<std::uint32_t, double>> mainChanges;
    // Audio-thread storage, sized at activation.
    std::int64_t steadyTime{};
    std::vector<clap_event_param_value_t> paramEvents;
    std::vector<clap_event_midi_t> midiEvents;
    std::vector<clap_event_midi_sysex_t> sysexEvents;
    std::vector<const clap_event_header_t*> eventOrder;
    std::vector<MidiEvent> midiOut;
    std::vector<float> silence;
    std::vector<float*> inputPointers;
    clap_event_transport_t transportEvent{};
    // Timers.
    struct Timer { clap_id id; std::uint32_t period; std::chrono::steady_clock::time_point next; };
    std::vector<Timer> timers;
    clap_id nextTimer = 1;
    bool editor{};

    // --- host callbacks -------------------------------------------------------
    static Impl& of(const clap_host_t* host) { return *static_cast<Impl*>(host->host_data); }
    const clap_host_thread_check_t threadCheck{
        [](const clap_host_t* h) { return of(h).mainThread == std::this_thread::get_id(); },
        [](const clap_host_t* h) { return currentAudioPlugin == &of(h); }};
    const clap_host_params_t hostParams{
        [](const clap_host_t* h, clap_param_rescan_flags) { of(h).rescanRequested = true; },
        [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
        [](const clap_host_t* h) { of(h).flushRequested = true; }};
    const clap_host_state_t hostState{[](const clap_host_t* h) { of(h).stateDirty = true; }};
    const clap_host_latency_t hostLatency{[](const clap_host_t* h) { of(h).restartRequested = true; }};
    const clap_host_tail_t hostTail{[](const clap_host_t*) {}};
    const clap_host_log_t hostLog{[](const clap_host_t*, clap_log_severity severity, const char* message) {
        if (std::getenv("CELL_HOST_LOG") && message) std::fprintf(stderr, "[clap %d] %s\n", int(severity), message);
    }};
    const clap_host_audio_ports_t hostPorts{
        [](const clap_host_t*, std::uint32_t) { return false; },
        [](const clap_host_t* h, std::uint32_t) { of(h).restartRequested = true; }};
    const clap_host_timer_support_t hostTimers{
        [](const clap_host_t* h, std::uint32_t period, clap_id* id) {
            auto& self = of(h);
            if (std::this_thread::get_id() != self.mainThread || !id) return false;
            const auto ms = std::max<std::uint32_t>(period, 10);
            *id = self.nextTimer++;
            self.timers.push_back({*id, ms, std::chrono::steady_clock::now() + std::chrono::milliseconds(ms)});
            return true;
        },
        [](const clap_host_t* h, clap_id id) {
            auto& self = of(h);
            const auto before = self.timers.size();
            std::erase_if(self.timers, [id](const Timer& t) { return t.id == id; });
            return self.timers.size() != before;
        }};
    const clap_host_gui_t hostGui{
        [](const clap_host_t*) {},
        [](const clap_host_t* h, std::uint32_t w, std::uint32_t hh) {
            auto& self = of(h);
            self.resizeWidth = w;
            self.resizeHeight = hh;
            self.editorResizeRequested = true;
            return true;
        },
        [](const clap_host_t*) { return false; }, [](const clap_host_t*) { return false; },
        [](const clap_host_t* h, bool) { of(h).editor = false; }};
    const clap_host_t host{CLAP_VERSION, this, "Cell", "Cell", "", "0.2",
        [](const clap_host_t* h, const char* id) -> const void* {
            auto& self = of(h);
            if (!std::strcmp(id, CLAP_EXT_THREAD_CHECK)) return &self.threadCheck;
            if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &self.hostParams;
            if (!std::strcmp(id, CLAP_EXT_STATE)) return &self.hostState;
            if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &self.hostLatency;
            if (!std::strcmp(id, CLAP_EXT_TAIL)) return &self.hostTail;
            if (!std::strcmp(id, CLAP_EXT_LOG)) return &self.hostLog;
            if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &self.hostPorts;
            if (!std::strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &self.hostTimers;
            if (!std::strcmp(id, CLAP_EXT_GUI)) return &self.hostGui;
            return nullptr;
        },
        [](const clap_host_t* h) { of(h).restartRequested = true; },
        [](const clap_host_t*) {},
        [](const clap_host_t* h) { of(h).callbackRequested = true; }};

    template <class T> const T* extension(const char* id) const { return static_cast<const T*>(plugin->get_extension(plugin, id)); }

    void readParameters() {
        parameterList.clear();
        if (!params) return;
        for (std::uint32_t i = 0; i < params->count(plugin); ++i) {
            clap_param_info_t info{};
            if (!params->get_info(plugin, i, &info)) continue;
            HostedParameter p;
            p.id = info.id;
            p.name = info.name;
            p.module = info.module;
            p.minimum = info.min_value;
            p.maximum = info.max_value;
            p.defaultValue = info.default_value;
            p.stepped = info.flags & CLAP_PARAM_IS_STEPPED;
            p.automatable = info.flags & CLAP_PARAM_IS_AUTOMATABLE;
            p.readOnly = info.flags & CLAP_PARAM_IS_READONLY;
            p.hidden = info.flags & CLAP_PARAM_IS_HIDDEN;
            parameterList.push_back(std::move(p));
        }
    }
    void readPorts() {
        inputs = outputs = 0;
        if (!ports) return;
        for (bool input : {true, false}) {
            for (std::uint32_t i = 0; i < ports->count(plugin, input); ++i) {
                clap_audio_port_info_t info{};
                if (!ports->get(plugin, i, input, &info)) continue;
                if (i == 0 || (info.flags & CLAP_AUDIO_PORT_IS_MAIN)) (input ? inputs : outputs) = info.channel_count;
                if (info.flags & CLAP_AUDIO_PORT_IS_MAIN) break;
            }
        }
    }

    // Flushes parameter changes on the main thread while not processing.
    void flush(const Change* changes, std::size_t count) {
        if (!params || !params->flush) return;
        std::vector<clap_event_param_value_t> events(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto& e = events[i];
            e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            e.param_id = changes[i].id;
            e.cookie = nullptr;
            e.note_id = -1; e.port_index = -1; e.channel = -1; e.key = -1;
            e.value = changes[i].value;
        }
        struct In { std::vector<clap_event_param_value_t>* events; } in{&events};
        const clap_input_events_t input{&in,
            [](const clap_input_events_t* list) { return std::uint32_t(static_cast<In*>(list->ctx)->events->size()); },
            [](const clap_input_events_t* list, std::uint32_t i) -> const clap_event_header_t* { return &(*static_cast<In*>(list->ctx)->events)[i].header; }};
        const clap_output_events_t output{this, [](const clap_output_events_t* list, const clap_event_header_t* e) {
            auto& self = *static_cast<Impl*>(list->ctx);
            if (e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE) {
                const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
                self.mainChanges.emplace_back(v->param_id, v->value);
            }
            return true;
        }};
        params->flush(plugin, &input, &output);
    }

    void stopProcessingFromMain() {
        // The host stopped calling process(); CLAP expects stop_processing on
        // the audio thread, which no longer runs, so it is called here.
        if (processing.exchange(false)) plugin->stop_processing(plugin);
    }

    ~Impl() {
        if (!plugin) return;
        if (editor && gui) { gui->hide(plugin); gui->destroy(plugin); }
        if (isActive) { stopProcessingFromMain(); plugin->deactivate(plugin); }
        plugin->destroy(plugin);
    }
};

HostedPlugin::HostedPlugin(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
HostedPlugin::~HostedPlugin() = default;

std::unique_ptr<HostedPlugin> HostedPlugin::load(const std::filesystem::path& file, std::string_view id, std::string& error) {
    auto impl = std::make_unique<Impl>();
    impl->module = openModule(file, error);
    if (!impl->module) return nullptr;
    const auto* factory = factoryOf(*impl->module);
    if (!factory) { error = "no plug-in factory"; return nullptr; }
    const clap_plugin_descriptor_t* chosen = nullptr;
    for (std::uint32_t i = 0; i < factory->get_plugin_count(factory) && !chosen; ++i)
        if (const auto* d = factory->get_plugin_descriptor(factory, i); d && d->id && (id.empty() || id == d->id)) chosen = d;
    if (!chosen) { error = "plug-in " + std::string(id) + " is not in " + file.string(); return nullptr; }
    impl->description = toDescription(*chosen, impl->module->file);
    impl->plugin = factory->create_plugin(factory, &impl->host, chosen->id);
    if (!impl->plugin) { error = "the factory did not create the plug-in"; return nullptr; }
    if (!impl->plugin->init(impl->plugin)) {
        impl->plugin->destroy(impl->plugin);
        impl->plugin = nullptr;
        error = "the plug-in failed to initialise";
        return nullptr;
    }
    auto& p = *impl;
    p.params = p.extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
    p.state = p.extension<clap_plugin_state_t>(CLAP_EXT_STATE);
    p.latencyExtension = p.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
    p.tailExtension = p.extension<clap_plugin_tail_t>(CLAP_EXT_TAIL);
    p.ports = p.extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
    p.gui = p.extension<clap_plugin_gui_t>(CLAP_EXT_GUI);
    p.timerExtension = p.extension<clap_plugin_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
    p.readParameters();
    p.readPorts();
    return std::unique_ptr<HostedPlugin>(new HostedPlugin(std::move(impl)));
}

const PluginDescription& HostedPlugin::description() const noexcept { return impl_->description; }
unsigned HostedPlugin::inputChannels() const noexcept { return impl_->inputs; }
unsigned HostedPlugin::outputChannels() const noexcept { return impl_->outputs; }
bool HostedPlugin::active() const noexcept { return impl_->isActive; }

bool HostedPlugin::activate(double sampleRate, std::uint32_t minimumFrames, std::uint32_t maximumFrames) {
    auto& p = *impl_;
    if (p.isActive) deactivate();
    if (!(sampleRate > 0) || maximumFrames == 0 || minimumFrames > maximumFrames) return false;
    p.readPorts();
    // Everything process() needs is allocated here.
    p.paramEvents.resize(1024);
    p.midiEvents.resize(2048);
    p.sysexEvents.resize(256);
    p.eventOrder.reserve(1024 + 2048 + 256 + 1);
    p.midiOut.clear();
    p.midiOut.reserve(2048);
    p.silence.assign(maximumFrames, 0.f);
    p.inputPointers.assign(std::max(1u, p.inputs), nullptr);
    if (!p.plugin->activate(p.plugin, sampleRate, minimumFrames, maximumFrames)) return false;
    p.isActive = true;
    p.rate = sampleRate;
    p.minFrames = minimumFrames;
    p.maxFrames = maximumFrames;
    p.restartRequested = false;
    return true;
}

void HostedPlugin::deactivate() {
    auto& p = *impl_;
    if (!p.isActive) return;
    p.stopProcessingFromMain();
    p.plugin->deactivate(p.plugin);
    p.isActive = false;
}

std::uint32_t HostedPlugin::latency() const {
    auto& p = *impl_;
    return p.latencyExtension && p.isActive ? p.latencyExtension->get(p.plugin) : 0;
}
std::uint32_t HostedPlugin::tail() const {
    auto& p = *impl_;
    return p.tailExtension && p.isActive ? p.tailExtension->get(p.plugin) : 0;
}

std::span<const HostedParameter> HostedPlugin::parameters() const noexcept { return impl_->parameterList; }

double HostedPlugin::value(std::uint32_t id) const {
    auto& p = *impl_;
    double v = 0;
    if (p.params && p.params->get_value(p.plugin, id, &v)) return v;
    return 0;
}

std::string HostedPlugin::valueText(std::uint32_t id, double value) const {
    auto& p = *impl_;
    char text[256]{};
    if (p.params && p.params->value_to_text && p.params->value_to_text(p.plugin, id, value, text, sizeof text)) return text;
    char fallback[64];
    std::snprintf(fallback, sizeof fallback, "%g", value);
    return fallback;
}

void HostedPlugin::setValue(std::uint32_t id, double value) {
    auto& p = *impl_;
    const Change change{id, value};
    if (p.processing.load()) {
        p.toAudio.push(change);
        return;
    }
    p.flush(&change, 1);
}

std::vector<std::pair<std::uint32_t, double>> HostedPlugin::takeParameterChanges() {
    auto& p = *impl_;
    Change c;
    while (p.fromAudio.pop(c)) p.mainChanges.emplace_back(c.id, c.value);
    return std::exchange(p.mainChanges, {});
}

std::vector<std::byte> HostedPlugin::saveState() {
    auto& p = *impl_;
    std::vector<std::byte> out;
    if (!p.state) return out;
    const clap_ostream_t stream{&out, [](const clap_ostream_t* s, const void* data, std::uint64_t size) -> std::int64_t {
        auto& v = *static_cast<std::vector<std::byte>*>(s->ctx);
        const auto* bytes = static_cast<const std::byte*>(data);
        v.insert(v.end(), bytes, bytes + size);
        return std::int64_t(size);
    }};
    if (!p.state->save(p.plugin, &stream)) out.clear();
    return out;
}

bool HostedPlugin::loadState(std::span<const std::byte> bytes) {
    auto& p = *impl_;
    if (!p.state) return false;
    struct Reader { std::span<const std::byte> data; std::size_t at{}; } reader{bytes};
    const clap_istream_t stream{&reader, [](const clap_istream_t* s, void* buffer, std::uint64_t size) -> std::int64_t {
        auto& r = *static_cast<Reader*>(s->ctx);
        const auto n = std::min<std::uint64_t>(size, r.data.size() - r.at);
        std::memcpy(buffer, r.data.data() + r.at, n);
        r.at += n;
        return std::int64_t(n);
    }};
    return p.state->load(p.plugin, &stream);
}

bool HostedPlugin::takeStateDirty() { return impl_->stateDirty.exchange(false); }

void HostedPlugin::idle() {
    auto& p = *impl_;
    if (p.callbackRequested.exchange(false)) p.plugin->on_main_thread(p.plugin);
    const auto now = std::chrono::steady_clock::now();
    if (p.timerExtension)
        for (std::size_t i = 0; i < p.timers.size(); ++i)  // a timer callback may (un)register timers
            if (now >= p.timers[i].next) {
                p.timers[i].next = now + std::chrono::milliseconds(p.timers[i].period);
                p.timerExtension->on_timer(p.plugin, p.timers[i].id);
            }
    if (p.rescanRequested.exchange(false)) p.readParameters();
    if (p.flushRequested.load() && !p.processing.load()) {
        p.flushRequested = false;
        p.flush(nullptr, 0);
    }
    // A restart waits until the audio thread has stopped processing.
    if (p.restartRequested.load() && p.isActive && !p.processing.load() && !p.inProcess.load()) {
        const auto rate = p.rate;
        const auto lo = p.minFrames, hi = p.maxFrames;
        deactivate();
        p.readParameters();
        activate(rate, lo, hi);
    }
}

bool HostedPlugin::hasEditor() const {
    auto& p = *impl_;
    return p.gui && p.gui->is_api_supported(p.plugin, windowApi(), false);
}

bool HostedPlugin::openEditor(std::uintptr_t parent, double scale, EditorSize& size) {
    auto& p = *impl_;
    if (!hasEditor() || p.editor || !parent) return false;
    if (!p.gui->create(p.plugin, windowApi(), false)) return false;
    p.editor = true;
    if (scale > 0) p.gui->set_scale(p.plugin, scale);
    clap_window_t window{};
    window.api = windowApi();
#if defined(_WIN32)
    window.win32 = reinterpret_cast<clap_hwnd>(parent);
#elif defined(__APPLE__)
    window.cocoa = reinterpret_cast<clap_nsview>(parent);
#else
    window.x11 = clap_xwnd(parent);
#endif
    if (!p.gui->set_parent(p.plugin, &window)) { closeEditor(); return false; }
    std::uint32_t w = 0, h = 0;
    p.gui->get_size(p.plugin, &w, &h);
    size = {w, h};
    p.gui->show(p.plugin);
    return true;
}

void HostedPlugin::closeEditor() {
    auto& p = *impl_;
    if (!p.editor || !p.gui) return;
    p.gui->hide(p.plugin);
    p.gui->destroy(p.plugin);
    p.editor = false;
}

bool HostedPlugin::editorOpen() const noexcept { return impl_->editor; }

bool HostedPlugin::takeEditorResize(EditorSize& size) {
    auto& p = *impl_;
    if (!p.editorResizeRequested.exchange(false)) return false;
    size = {p.resizeWidth.load(), p.resizeHeight.load()};
    return true;
}

EditorSize HostedPlugin::resizeEditor(EditorSize wanted) {
    auto& p = *impl_;
    if (!p.editor || !p.gui) return {};
    std::uint32_t w = wanted.width, h = wanted.height;
    if (!p.gui->can_resize(p.plugin)) { p.gui->get_size(p.plugin, &w, &h); return {w, h}; }
    p.gui->adjust_size(p.plugin, &w, &h);
    p.gui->set_size(p.plugin, w, h);
    return {w, h};
}

// --- audio thread ----------------------------------------------------------------

bool HostedPlugin::process(const float* const* inputs, float* const* outputs, std::uint32_t frames, std::span<const MidiEvent> midi,
                           const Transport* transport) noexcept {
    auto& p = *impl_;
    const auto silenceOutputs = [&] {
        for (unsigned c = 0; c < p.outputs; ++c) if (outputs && outputs[c]) std::fill_n(outputs[c], frames, 0.f);
    };
    p.midiOut.clear();
    if (!p.isActive || frames == 0 || frames > p.maxFrames) { silenceOutputs(); return false; }
    p.inProcess.store(true);
    struct Leave { Impl& p; ~Leave() { currentAudioPlugin = nullptr; p.inProcess.store(false); } } leave{p};
    currentAudioPlugin = &p;
    if (p.restartRequested.load()) {
        // idle() restarts the plug-in once processing has stopped.
        if (p.processing.exchange(false)) p.plugin->stop_processing(p.plugin);
        silenceOutputs();
        return false;
    }
    if (!p.processing.load()) {
        if (!p.plugin->start_processing(p.plugin)) { silenceOutputs(); return false; }
        p.processing.store(true);
    }

    // Input events: queued parameter changes at frame 0, then MIDI in order.
    p.eventOrder.clear();
    std::size_t paramCount = 0, midiCount = 0, sysexCount = 0;
    Change change;
    while (paramCount < p.paramEvents.size() && p.toAudio.pop(change)) {
        auto& e = p.paramEvents[paramCount++];
        e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        e.param_id = change.id;
        e.cookie = nullptr;
        e.note_id = -1; e.port_index = -1; e.channel = -1; e.key = -1;
        e.value = change.value;
        p.eventOrder.push_back(&e.header);
    }
    for (const auto& m : midi) {
        const auto frame = std::min(m.frame, frames - 1);
        if (!m.sysEx.empty()) {
            if (sysexCount == p.sysexEvents.size()) continue;
            auto& e = p.sysexEvents[sysexCount++];
            e.header = {sizeof(e), frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI_SYSEX, 0};
            e.port_index = 0;
            e.buffer = m.sysEx.data();
            e.size = std::uint32_t(m.sysEx.size());
            p.eventOrder.push_back(&e.header);
        } else if (m.size > 0) {
            if (midiCount == p.midiEvents.size()) continue;
            auto& e = p.midiEvents[midiCount++];
            e.header = {sizeof(e), frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
            e.port_index = 0;
            e.data[0] = m.data[0];
            e.data[1] = m.size > 1 ? m.data[1] : 0;
            e.data[2] = m.size > 2 ? m.data[2] : 0;
            p.eventOrder.push_back(&e.header);
        }
    }
    const clap_input_events_t in{&p,
        [](const clap_input_events_t* list) { return std::uint32_t(static_cast<Impl*>(list->ctx)->eventOrder.size()); },
        [](const clap_input_events_t* list, std::uint32_t i) { return static_cast<Impl*>(list->ctx)->eventOrder[i]; }};
    const clap_output_events_t out{&p, [](const clap_output_events_t* list, const clap_event_header_t* e) {
        auto& self = *static_cast<Impl*>(list->ctx);
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
        if (e->type == CLAP_EVENT_PARAM_VALUE) {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
            return self.fromAudio.push({v->param_id, v->value});
        }
        if (e->type == CLAP_EVENT_MIDI && self.midiOut.size() < self.midiOut.capacity()) {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(e);
            MidiEvent event;
            event.frame = e->time;
            event.data = {m->data[0], m->data[1], m->data[2]};
            event.size = 3;
            self.midiOut.push_back(event);
        }
        return true;
    }};

    if (transport) {
        auto& t = p.transportEvent;
        t.header = {sizeof(t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        t.flags = 0;
        if (transport->tempoValid) { t.flags |= CLAP_TRANSPORT_HAS_TEMPO; t.tempo = transport->tempo; t.tempo_inc = transport->tempoIncrement; }
        if (transport->beatPositionValid) {
            t.flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
            t.song_pos_beats = clap_beattime(std::llround(transport->beatPosition * double(CLAP_BEATTIME_FACTOR)));
        }
        if (transport->samplePositionValid && p.rate > 0) {
            t.flags |= CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
            t.song_pos_seconds = clap_sectime(std::llround(double(transport->samplePosition) / p.rate * double(CLAP_SECTIME_FACTOR)));
        }
        t.flags |= CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
        t.tsig_num = transport->numerator;
        t.tsig_denom = transport->denominator;
        if (transport->playing) t.flags |= CLAP_TRANSPORT_IS_PLAYING;
        if (transport->recording) t.flags |= CLAP_TRANSPORT_IS_RECORDING;
        if (transport->looping && transport->loopPointsValid) {
            t.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
            t.loop_start_beats = clap_beattime(std::llround(transport->loopStartBeat * double(CLAP_BEATTIME_FACTOR)));
            t.loop_end_beats = clap_beattime(std::llround(transport->loopEndBeat * double(CLAP_BEATTIME_FACTOR)));
        }
    }

    // A missing input reads silence.
    for (unsigned c = 0; c < p.inputs; ++c)
        p.inputPointers[c] = inputs && inputs[c] ? const_cast<float*>(inputs[c]) : p.silence.data();
    clap_audio_buffer_t inBuffer{p.inputPointers.data(), nullptr, p.inputs, 0, 0};
    clap_audio_buffer_t outBuffer{const_cast<float**>(outputs), nullptr, p.outputs, 0, 0};
    clap_process_t process{};
    process.steady_time = p.steadyTime;
    process.frames_count = frames;
    process.transport = transport ? &p.transportEvent : nullptr;
    process.audio_inputs = p.inputs ? &inBuffer : nullptr;
    process.audio_inputs_count = p.inputs ? 1 : 0;
    process.audio_outputs = p.outputs ? &outBuffer : nullptr;
    process.audio_outputs_count = p.outputs ? 1 : 0;
    process.in_events = &in;
    process.out_events = &out;
    const auto status = p.plugin->process(p.plugin, &process);
    p.steadyTime += frames;
    if (status == CLAP_PROCESS_ERROR) { silenceOutputs(); return false; }
    return true;
}

std::span<const MidiEvent> HostedPlugin::outputMidi() const noexcept { return impl_->midiOut; }

} // namespace cell::hosting
