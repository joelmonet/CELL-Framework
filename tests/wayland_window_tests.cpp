// Original Cell Framework implementation; see LICENSE.
// The Wayland window against a small compositor built on libwayland-server
// (loaded at run time) in this process. The client talks real Wayland wire
// protocol through libwayland-client; the compositor records every commit.
// Covers configure, shared-memory frames (pixel-identical to Blend2D), damage,
// buffer scale, frame-callback pacing, pointer and keyboard input through an
// xkbcommon keymap, key repeat, and close requests.
#include <cell/ui.hpp>
#include "presentation.hpp"
#include "wayland_runtime.hpp"
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace ui = cell::ui;
namespace wl = cell::ui::detail::wayland;
using namespace std::chrono_literals;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

// --- libwayland-server -------------------------------------------------------
struct Res;  // wl_resource
struct Cli;  // wl_client
struct Server {
    void* lib{};
    void* (*displayCreate)(){};
    const char* (*addSocketAuto)(void*){};
    void* (*eventLoop)(void*){};
    int (*dispatch)(void*, int){};
    void (*flushClients)(void*){};
    void (*displayDestroy)(void*){};
    int (*initShm)(void*){};
    void* (*globalCreate)(void*, const wl::Interface*, int, void*, void (*)(Cli*, void*, std::uint32_t, std::uint32_t)){};
    Res* (*resourceCreate)(Cli*, const wl::Interface*, int, std::uint32_t){};
    void (*setImplementation)(Res*, const void*, void*, void (*)(Res*)){};
    void* (*userData)(Res*){};
    void (*postEvent)(Res*, std::uint32_t, ...){};
    void (*destroy)(Res*){};
    int (*version)(Res*){};
    std::uint32_t (*nextSerial)(void*){};
    void* (*shmBufferGet)(Res*){};
    void* (*shmData)(void*){};
    std::int32_t (*shmStride)(void*){};
    std::int32_t (*shmWidth)(void*){};
    std::int32_t (*shmHeight)(void*){};
    void (*beginAccess)(void*){};
    void (*endAccess)(void*){};
    const wl::Interface *compositor{}, *surface{}, *region{}, *callback{}, *seat{}, *pointer{}, *keyboard{}, *output{};
    bool load() {
        lib = dlopen("libwayland-server.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return false;
        const auto f = [&](auto& target, const char* name) { target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(dlsym(lib, name)); return target != nullptr; };
        const auto i = [&](const wl::Interface*& target, const char* name) { target = static_cast<const wl::Interface*>(dlsym(lib, name)); return target != nullptr; };
        return f(displayCreate, "wl_display_create") && f(addSocketAuto, "wl_display_add_socket_auto") && f(eventLoop, "wl_display_get_event_loop") &&
               f(dispatch, "wl_event_loop_dispatch") && f(flushClients, "wl_display_flush_clients") && f(displayDestroy, "wl_display_destroy") &&
               f(initShm, "wl_display_init_shm") && f(globalCreate, "wl_global_create") && f(resourceCreate, "wl_resource_create") &&
               f(setImplementation, "wl_resource_set_implementation") && f(userData, "wl_resource_get_user_data") &&
               f(postEvent, "wl_resource_post_event") && f(destroy, "wl_resource_destroy") && f(version, "wl_resource_get_version") &&
               f(nextSerial, "wl_display_next_serial") && f(shmBufferGet, "wl_shm_buffer_get") && f(shmData, "wl_shm_buffer_get_data") &&
               f(shmStride, "wl_shm_buffer_get_stride") && f(shmWidth, "wl_shm_buffer_get_width") && f(shmHeight, "wl_shm_buffer_get_height") &&
               f(beginAccess, "wl_shm_buffer_begin_access") && f(endAccess, "wl_shm_buffer_end_access") &&
               i(compositor, "wl_compositor_interface") && i(surface, "wl_surface_interface") && i(region, "wl_region_interface") &&
               i(callback, "wl_callback_interface") && i(seat, "wl_seat_interface") && i(pointer, "wl_pointer_interface") &&
               i(keyboard, "wl_keyboard_interface") && i(output, "wl_output_interface");
    }
};
Server S;

// xkbcommon keymap for the keyboard.
std::string usKeymap() {
    void* lib = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return {};
    struct Names { const char *rules, *model, *layout, *variant, *options; };
    auto contextNew = reinterpret_cast<void* (*)(int)>(dlsym(lib, "xkb_context_new"));
    auto fromNames = reinterpret_cast<void* (*)(void*, const Names*, int)>(dlsym(lib, "xkb_keymap_new_from_names"));
    auto asString = reinterpret_cast<char* (*)(void*, int)>(dlsym(lib, "xkb_keymap_get_as_string"));
    if (!contextNew || !fromNames || !asString) return {};
    void* context = contextNew(0);
    const Names names{"evdev", "pc105", "us", "", ""};
    void* keymap = context ? fromNames(context, &names, 0) : nullptr;
    char* text = keymap ? asString(keymap, 1) : nullptr;
    std::string result = text ? text : "";
    std::free(text);
    return result;
}

// --- the compositor ------------------------------------------------------------
struct Frame { int width{}, height{}, scale = 1; std::vector<std::uint32_t> pixels; std::vector<std::array<int, 4>> damage; };

struct Compositor {
    void* display{};
    std::string socket;
    std::thread thread;
    std::atomic<bool> stop{};
    std::mutex mutex;
    std::vector<std::function<void()>> tasks;
    // Server-thread state.
    Res *surface{}, *xdgSurface{}, *toplevel{}, *pointer{}, *keyboard{}, *output{}, *pendingBuffer{};
    std::vector<Res*> pendingCallbacks, frameCallbacks;
    std::vector<std::array<int, 4>> pendingDamage;
    int pendingScale = 1, bufferScale = 1;
    bool holdFrames{}, configuredOnce{};
    std::string title, keymap;
    // Shared with the test thread under `mutex`.
    std::vector<Frame> commits;
    int acks{};

    // Runs `task` on the compositor thread and waits for it.
    void run(std::function<void()> task) {
        std::promise<void> done;
        auto future = done.get_future();
        { std::lock_guard lock(mutex); tasks.push_back([&] { task(); done.set_value(); }); }
        future.wait();
    }
    std::uint32_t serial() { return S.nextSerial(display); }

    // Request handlers (server side signatures: client, resource, arguments).
    static Compositor* self(Res* r) { return static_cast<Compositor*>(S.userData(r)); }
    static void noop(Cli*, Res*) {}
    static void destroyRequest(Cli*, Res* r) { S.destroy(r); }

    // Initial configure: an initial commit with no buffer gets 0x0 (client picks).
    void configure(int width, int height) {
        if (!toplevel || !xdgSurface) return;
        wl::Array states{0, 0, nullptr};
        S.postEvent(toplevel, 0, width, height, &states);
        S.postEvent(xdgSurface, 0, serial());
    }

    void commit() {
        // Like real compositors: the first commit is answered with a configure.
        if (!configuredOnce && toplevel) { configuredOnce = true; configure(0, 0); }
        bufferScale = pendingScale;
        for (auto* cb : pendingCallbacks) frameCallbacks.push_back(cb);
        pendingCallbacks.clear();
        if (pendingBuffer) {
            Frame f;
            auto* shm = S.shmBufferGet(pendingBuffer);
            if (shm) {
                S.beginAccess(shm);
                f.width = S.shmWidth(shm);
                f.height = S.shmHeight(shm);
                const auto stride = S.shmStride(shm);
                const auto* data = static_cast<const std::byte*>(S.shmData(shm));
                f.pixels.resize(std::size_t(f.width) * std::size_t(f.height));
                for (int y = 0; y < f.height; ++y) std::memcpy(f.pixels.data() + std::size_t(y) * std::size_t(f.width), data + y * stride, std::size_t(f.width) * 4);
                S.endAccess(shm);
            }
            f.scale = bufferScale;
            f.damage = pendingDamage;
            S.postEvent(pendingBuffer, 0);  // wl_buffer.release: copied, so free at once
            pendingBuffer = nullptr;
            std::lock_guard lock(mutex);
            commits.push_back(std::move(f));
        }
        pendingDamage.clear();
        if (!holdFrames) releaseFrames();
    }
    void releaseFrames() {
        for (auto* cb : frameCallbacks) { S.postEvent(cb, 0, std::uint32_t(0)); S.destroy(cb); }
        frameCallbacks.clear();
    }

    struct SurfaceRequests {
        void (*destroy)(Cli*, Res*); void (*attach)(Cli*, Res*, Res*, std::int32_t, std::int32_t);
        void (*damage)(Cli*, Res*, std::int32_t, std::int32_t, std::int32_t, std::int32_t); void (*frame)(Cli*, Res*, std::uint32_t);
        void (*opaque)(Cli*, Res*, Res*); void (*input)(Cli*, Res*, Res*); void (*commit)(Cli*, Res*); void (*transform)(Cli*, Res*, std::int32_t);
        void (*scale)(Cli*, Res*, std::int32_t); void (*damageBuffer)(Cli*, Res*, std::int32_t, std::int32_t, std::int32_t, std::int32_t);
        void (*offset)(Cli*, Res*, std::int32_t, std::int32_t);
    };
    static inline const SurfaceRequests surfaceRequests{
        &destroyRequest,
        [](Cli*, Res* r, Res* buffer, std::int32_t, std::int32_t) { self(r)->pendingBuffer = buffer; },
        [](Cli*, Res*, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {},
        [](Cli* c, Res* r, std::uint32_t id) {
            auto* cb = S.resourceCreate(c, S.callback, 1, id);
            self(r)->pendingCallbacks.push_back(cb);
        },
        [](Cli*, Res*, Res*) {}, [](Cli*, Res*, Res*) {},
        [](Cli*, Res* r) { self(r)->commit(); },
        [](Cli*, Res*, std::int32_t) {},
        [](Cli*, Res* r, std::int32_t s) { self(r)->pendingScale = s; },
        [](Cli*, Res* r, std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h) { self(r)->pendingDamage.push_back({x, y, w, h}); },
        [](Cli*, Res*, std::int32_t, std::int32_t) {}};
    struct CompositorRequests { void (*createSurface)(Cli*, Res*, std::uint32_t); void (*createRegion)(Cli*, Res*, std::uint32_t); };
    struct RegionRequests { void (*destroy)(Cli*, Res*); void (*add)(Cli*, Res*, int, int, int, int); void (*subtract)(Cli*, Res*, int, int, int, int); };
    static inline const RegionRequests regionRequests{&destroyRequest, [](Cli*, Res*, int, int, int, int) {}, [](Cli*, Res*, int, int, int, int) {}};
    static inline const CompositorRequests compositorRequests{
        [](Cli* c, Res* r, std::uint32_t id) {
            auto* me = self(r);
            auto* s = S.resourceCreate(c, S.surface, S.version(r), id);
            S.setImplementation(s, &surfaceRequests, me, nullptr);
            if (!me->surface) me->surface = s;  // the first surface is the window; later ones are cursors
        },
        [](Cli* c, Res* r, std::uint32_t id) { S.setImplementation(S.resourceCreate(c, S.region, S.version(r), id), &regionRequests, self(r), nullptr); }};

    struct ToplevelRequests {
        void (*destroy)(Cli*, Res*); void (*setParent)(Cli*, Res*, Res*); void (*setTitle)(Cli*, Res*, const char*); void (*setAppId)(Cli*, Res*, const char*);
        void (*menu)(Cli*, Res*, Res*, std::uint32_t, int, int); void (*move)(Cli*, Res*, Res*, std::uint32_t); void (*resize)(Cli*, Res*, Res*, std::uint32_t, std::uint32_t);
        void (*maxSize)(Cli*, Res*, int, int); void (*minSize)(Cli*, Res*, int, int); void (*maximize)(Cli*, Res*); void (*unmaximize)(Cli*, Res*);
        void (*fullscreen)(Cli*, Res*, Res*); void (*unfullscreen)(Cli*, Res*); void (*minimize)(Cli*, Res*);
    };
    static inline const ToplevelRequests toplevelRequests{
        &destroyRequest, [](Cli*, Res*, Res*) {}, [](Cli*, Res* r, const char* t) { self(r)->title = t; }, [](Cli*, Res*, const char*) {},
        [](Cli*, Res*, Res*, std::uint32_t, int, int) {}, [](Cli*, Res*, Res*, std::uint32_t) {}, [](Cli*, Res*, Res*, std::uint32_t, std::uint32_t) {},
        [](Cli*, Res*, int, int) {}, [](Cli*, Res*, int, int) {}, &noop, &noop, [](Cli*, Res*, Res*) {}, &noop, &noop};
    struct XdgSurfaceRequests {
        void (*destroy)(Cli*, Res*); void (*getToplevel)(Cli*, Res*, std::uint32_t); void (*getPopup)(Cli*, Res*, std::uint32_t, Res*, Res*);
        void (*geometry)(Cli*, Res*, int, int, int, int); void (*ack)(Cli*, Res*, std::uint32_t);
    };
    static inline const XdgSurfaceRequests xdgSurfaceRequests{
        &destroyRequest,
        [](Cli* c, Res* r, std::uint32_t id) {
            auto* me = self(r);
            me->toplevel = S.resourceCreate(c, &wl::xdgToplevel, S.version(r), id);
            S.setImplementation(me->toplevel, &toplevelRequests, me, nullptr);
        },
        [](Cli*, Res*, std::uint32_t, Res*, Res*) {}, [](Cli*, Res*, int, int, int, int) {},
        [](Cli*, Res* r, std::uint32_t) { std::lock_guard lock(self(r)->mutex); ++self(r)->acks; }};
    struct WmBaseRequests { void (*destroy)(Cli*, Res*); void (*positioner)(Cli*, Res*, std::uint32_t); void (*get)(Cli*, Res*, std::uint32_t, Res*); void (*pong)(Cli*, Res*, std::uint32_t); };
    static inline const WmBaseRequests wmBaseRequests{
        &destroyRequest, [](Cli*, Res*, std::uint32_t) {},
        [](Cli* c, Res* r, std::uint32_t id, Res*) {
            auto* me = self(r);
            me->xdgSurface = S.resourceCreate(c, &wl::xdgSurface, S.version(r), id);
            S.setImplementation(me->xdgSurface, &xdgSurfaceRequests, me, nullptr);
        },
        [](Cli*, Res*, std::uint32_t) {}};
    struct PointerRequests { void (*setCursor)(Cli*, Res*, std::uint32_t, Res*, int, int); void (*release)(Cli*, Res*); };
    static inline const PointerRequests pointerRequests{[](Cli*, Res*, std::uint32_t, Res*, int, int) {}, &destroyRequest};
    struct KeyboardRequests { void (*release)(Cli*, Res*); };
    static inline const KeyboardRequests keyboardRequests{&destroyRequest};
    struct SeatRequests { void (*getPointer)(Cli*, Res*, std::uint32_t); void (*getKeyboard)(Cli*, Res*, std::uint32_t); void (*getTouch)(Cli*, Res*, std::uint32_t); void (*release)(Cli*, Res*); };
    static inline const SeatRequests seatRequests{
        [](Cli* c, Res* r, std::uint32_t id) { auto* me = self(r); me->pointer = S.resourceCreate(c, S.pointer, S.version(r), id); S.setImplementation(me->pointer, &pointerRequests, me, nullptr); },
        [](Cli* c, Res* r, std::uint32_t id) {
            auto* me = self(r);
            me->keyboard = S.resourceCreate(c, S.keyboard, S.version(r), id);
            S.setImplementation(me->keyboard, &keyboardRequests, me, nullptr);
            if (!me->keymap.empty()) {
                const int fd = memfd_create("keymap", MFD_CLOEXEC);
                const auto size = me->keymap.size() + 1;
                if (fd >= 0 && write(fd, me->keymap.c_str(), size) == ssize_t(size)) S.postEvent(me->keyboard, 0, std::uint32_t(1), fd, std::uint32_t(size));
                if (fd >= 0) close(fd);
            }
            if (S.version(me->keyboard) >= 4) S.postEvent(me->keyboard, 5, std::int32_t(50), std::int32_t(150));  // 50 Hz after 150 ms
        },
        [](Cli*, Res*, std::uint32_t) {}, &destroyRequest};
    struct OutputRequests { void (*release)(Cli*, Res*); };
    static inline const OutputRequests outputRequests{&destroyRequest};

    void start() {
        display = S.displayCreate();
        need(display != nullptr, "wl_display_create failed");
        need(S.initShm(display) == 0, "wl_display_init_shm failed");
        const char* name = S.addSocketAuto(display);
        need(name != nullptr, "no Wayland socket");
        socket = name;
        keymap = usKeymap();
        S.globalCreate(display, S.compositor, 4, this, [](Cli* c, void* data, std::uint32_t version, std::uint32_t id) {
            S.setImplementation(S.resourceCreate(c, S.compositor, int(version), id), &compositorRequests, data, nullptr);
        });
        S.globalCreate(display, &wl::xdgWmBase, 2, this, [](Cli* c, void* data, std::uint32_t version, std::uint32_t id) {
            S.setImplementation(S.resourceCreate(c, &wl::xdgWmBase, int(version), id), &wmBaseRequests, data, nullptr);
        });
        S.globalCreate(display, S.seat, 5, this, [](Cli* c, void* data, std::uint32_t version, std::uint32_t id) {
            auto* seat = S.resourceCreate(c, S.seat, int(version), id);
            S.setImplementation(seat, &seatRequests, data, nullptr);
            S.postEvent(seat, 0, std::uint32_t(3));  // pointer and keyboard
        });
        S.globalCreate(display, S.output, 2, this, [](Cli* c, void* data, std::uint32_t version, std::uint32_t id) {
            auto* me = static_cast<Compositor*>(data);
            me->output = S.resourceCreate(c, S.output, int(version), id);
            S.setImplementation(me->output, &outputRequests, me, nullptr);
            S.postEvent(me->output, 3, std::int32_t(1));  // scale 1 for now
            S.postEvent(me->output, 2);                   // done
        });
        thread = std::thread([this] {
            auto* loop = S.eventLoop(display);
            while (!stop) {
                std::vector<std::function<void()>> now;
                { std::lock_guard lock(mutex); now.swap(tasks); }
                for (auto& task : now) task();
                S.dispatch(loop, 5);
                S.flushClients(display);
            }
        });
    }
    ~Compositor() {
        stop = true;
        if (thread.joinable()) thread.join();
        if (display) S.displayDestroy(display);
    }
    std::size_t commitCount() { std::lock_guard lock(mutex); return commits.size(); }
    Frame lastCommit() { std::lock_guard lock(mutex); return commits.empty() ? Frame{} : commits.back(); }
};

// --- the editor ----------------------------------------------------------------
struct Panel final : ui::Editor {
    std::vector<ui::PointerEvent> pointers;
    std::vector<ui::KeyEvent> keys;
    int visibilityChanges{};
    bool visible{};
    double level = .4;
    std::vector<ui::LayerInfo> list{{3, {240, 20, 40, 120}}};
    void paint(ui::Canvas& c, ui::Rect b) override {
        c.gradient(b, ui::Color{0xff20303c}, ui::Color{0xff101418});
        c.rounded({20, 20, 180, 90}, 10, ui::Color{0xff4070a0});
        c.text({30, 60}, "Wayland", 18, ui::Color{0xffffffff});
    }
    std::span<const ui::LayerInfo> layers() const noexcept override { return list; }
    void paintLayer(std::uint32_t, ui::Canvas& c, ui::Rect b) override {
        c.fill({b.x, b.y + b.height * (1 - level), b.width, b.height * level}, ui::Color{0xff40e080});
    }
    bool pointer(const ui::PointerEvent& e) override { pointers.push_back(e); return true; }
    bool keyboard(const ui::KeyEvent& e) override { keys.push_back(e); return true; }
    void visibility(bool value) override { visible = value; ++visibilityChanges; }
    const char* title() const noexcept override { return "Cell Wayland Test"; }
};

std::vector<std::uint32_t> reference(Panel& editor, int width, int height, int scale) {
    ui::Surface s;
    s.resize(width * scale, height * scale);
    s.render([&](ui::Canvas& c) { c.scale(scale, scale); ui::paintWithLayers(c, editor, {0, 0, double(width), double(height)}); });
    std::vector<std::uint32_t> out(std::size_t(s.width()) * std::size_t(s.height()));
    for (int y = 0; y < s.height(); ++y)
        std::memcpy(out.data() + std::size_t(y) * std::size_t(s.width()), static_cast<const std::byte*>(s.pixels()) + y * s.stride(), std::size_t(s.width()) * 4);
    return out;
}

template <class F> bool until(ui::Window& window, F&& condition, std::chrono::milliseconds limit = 3000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        window.poll();
        if (condition()) return true;
        std::this_thread::sleep_for(4ms);
    }
    return false;
}
} // namespace

int main() {
    try {
        if (!wl::client().loaded()) { std::cout << "SKIP Wayland: libwayland-client is not available\n"; return 0; }
        if (!S.load()) { std::cout << "SKIP Wayland: libwayland-server is not available\n"; return 0; }
        const auto runtime = std::filesystem::temp_directory_path() / ("cell-wayland-" + std::to_string(getpid()));
        std::filesystem::create_directories(runtime);
        std::filesystem::permissions(runtime, std::filesystem::perms::owner_all);
        ::setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
        Compositor compositor;
        compositor.start();
        ::setenv("WAYLAND_DISPLAY", compositor.socket.c_str(), 1);
        ::setenv("CELL_UI_BACKEND", "wayland", 1);

        Panel editor;
        ui::Window window(editor);
        const bool opened = window.open(0, 320, 200);
        need(opened, "the window did not open on Wayland: " + window.presentationStats().fallbackReason);
        need(window.nativeHandle() != 0, "the native handle is the wl_surface");
        window.show(true);
        need(until(window, [&] { return compositor.commitCount() > 0; }), "no frame was committed");
        std::cout << "PASS open: xdg-shell configure, title '" << [&] { std::string t; compositor.run([&] { t = compositor.title; }); return t; }() << "'\n";

        auto frame = compositor.lastCommit();
        need(frame.width == 320 && frame.height == 200 && frame.scale == 1, "first frame size");
        need(frame.pixels == reference(editor, 320, 200, 1), "the committed frame equals a Blend2D render");
        std::cout << "PASS frames: the shared-memory buffer is pixel-identical to a Blend2D render\n";

        // A layer refresh damages only the layer.
        editor.level = .9;
        editor.refreshLayer(3);
        const auto before = compositor.commitCount();
        need(until(window, [&] { return compositor.commitCount() > before; }), "the layer refresh was not committed");
        frame = compositor.lastCommit();
        need(frame.damage.size() == 1 && frame.damage[0] == std::array<int, 4>{240, 20, 40, 120}, "only the layer is damaged");
        need(frame.pixels == reference(editor, 320, 200, 1), "the layer refresh is correct");
        need(window.presentationStats().layerOnlyFrames >= 1, "the layer-only frame is counted");
        std::cout << "PASS damage: a layer refresh commits only the layer's rectangle\n";

        // Frame callbacks: while the compositor holds them, nothing new is committed.
        compositor.run([&] { compositor.holdFrames = true; });
        editor.invalidate();
        until(window, [] { return false; }, 120ms);  // one commit may already have its callback
        const auto held = compositor.commitCount();
        for (int i = 0; i < 5; ++i) { editor.invalidate(); until(window, [] { return false; }, 40ms); }
        need(compositor.commitCount() == held, "no commits while frame callbacks are withheld");
        compositor.run([&] { compositor.holdFrames = false; compositor.releaseFrames(); });
        need(until(window, [&] { return compositor.commitCount() > held; }), "drawing resumes when the frame callback arrives");
        std::cout << "PASS pacing: frames wait for the compositor's frame callbacks\n";

        // Configure to a new size.
        compositor.run([&] { compositor.configure(400, 260); });
        need(until(window, [&] { const auto f = compositor.lastCommit(); return f.width == 400 && f.height == 260; }), "resize to 400x260");
        need(compositor.lastCommit().pixels == reference(editor, 400, 260, 1), "the resized frame is correct");
        // HiDPI: the output reports scale 2 and the surface enters it.
        compositor.run([&] {
            S.postEvent(compositor.output, 3, std::int32_t(2));
            S.postEvent(compositor.output, 2);
            S.postEvent(compositor.surface, 0, compositor.output);
        });
        need(until(window, [&] { const auto f = compositor.lastCommit(); return f.scale == 2 && f.width == 800; }), "a scale-2 frame");
        need(compositor.lastCommit().pixels == reference(editor, 400, 260, 2), "the scale-2 frame is correct");
        need(window.contentScaleFactor() == 2 && editor.nativeWindowScale == 2, "the editor sees scale 2");
        std::cout << "PASS scale: configure to 400x260, then buffer scale 2 (800x520) on a scale-2 output\n";

        // Pointer input in logical coordinates.
        need(std::all_of(editor.pointers.begin(), editor.pointers.end(), [](const ui::PointerEvent& e) { return e.action == ui::PointerAction::cancel; }),
             "resizes and scale changes cancel input gestures");
        editor.pointers.clear();
        compositor.run([&] {
            S.postEvent(compositor.pointer, 0, compositor.serial(), compositor.surface, wl::Fixed(50 * 256), wl::Fixed(40 * 256));
            S.postEvent(compositor.pointer, 2, std::uint32_t(10), wl::Fixed(int(60.5 * 256)), wl::Fixed(45 * 256));
            S.postEvent(compositor.pointer, 3, compositor.serial(), std::uint32_t(20), std::uint32_t(0x110), std::uint32_t(1));
            S.postEvent(compositor.pointer, 3, compositor.serial(), std::uint32_t(30), std::uint32_t(0x110), std::uint32_t(0));
            S.postEvent(compositor.pointer, 3, compositor.serial(), std::uint32_t(120), std::uint32_t(0x110), std::uint32_t(1));
            S.postEvent(compositor.pointer, 3, compositor.serial(), std::uint32_t(130), std::uint32_t(0x110), std::uint32_t(0));
            S.postEvent(compositor.pointer, 4, std::uint32_t(140), std::uint32_t(0), wl::Fixed(-10 * 256));
            S.postEvent(compositor.pointer, 3, compositor.serial(), std::uint32_t(150), std::uint32_t(0x111), std::uint32_t(1));
        });
        need(until(window, [&] { return editor.pointers.size() >= 8; }), "pointer events arrive: " + std::to_string(editor.pointers.size()));
        const auto& p = editor.pointers;
        need(p[1].action == ui::PointerAction::move && p[1].position.x == 60.5 && p[1].position.y == 45, "motion in logical coordinates");
        need(p[2].action == ui::PointerAction::down && !p[2].reset && p[3].action == ui::PointerAction::up, "press and release");
        need(p[4].action == ui::PointerAction::down && p[4].reset, "a second press within 300 ms is a double click");
        need(p[6].action == ui::PointerAction::wheel && p[6].wheel > 0, "scrolling up");
        need(p[7].action == ui::PointerAction::context, "the right button opens a context menu");
        std::cout << "PASS pointer: motion, buttons, double click, wheel and context in logical coordinates\n";

        // Keyboard through the xkbcommon keymap.
        const bool haveXkb = wl::xkb().loaded() && !compositor.keymap.empty();
        compositor.run([&] {
            wl::Array none{0, 0, nullptr};
            S.postEvent(compositor.keyboard, 1, compositor.serial(), compositor.surface, &none);
            const auto key = [&](std::uint32_t code, bool down) { S.postEvent(compositor.keyboard, 3, compositor.serial(), std::uint32_t(0), code, std::uint32_t(down)); };
            key(30, true); key(30, false);                                                   // a
            S.postEvent(compositor.keyboard, 4, compositor.serial(), std::uint32_t(1), std::uint32_t(0), std::uint32_t(0), std::uint32_t(0));  // shift
            key(30, true); key(30, false);                                                   // A
            S.postEvent(compositor.keyboard, 4, compositor.serial(), std::uint32_t(0), std::uint32_t(0), std::uint32_t(0), std::uint32_t(0));
            key(105, true); key(105, false);                                                 // left
            key(15, true); key(15, false);                                                   // tab
        });
        need(until(window, [&] { return editor.keys.size() >= 4; }), "key events arrive");
        need(editor.keys[0].text == U'a' && !editor.keys[0].shift, "'a'");
        need(editor.keys[1].text == U'A' && editor.keys[1].shift, "shift gives 'A'");
        need(editor.keys[2].key == ui::keys::left && editor.keys[3].key == 9, "arrow and tab keys map to Cell codes");
        // Key repeat: hold 'b' for 400 ms at 50 Hz after 150 ms.
        editor.keys.clear();
        compositor.run([&] { S.postEvent(compositor.keyboard, 3, compositor.serial(), std::uint32_t(0), std::uint32_t(48), std::uint32_t(1)); });
        until(window, [] { return false; }, 400ms);
        compositor.run([&] { S.postEvent(compositor.keyboard, 3, compositor.serial(), std::uint32_t(0), std::uint32_t(48), std::uint32_t(0)); });
        until(window, [] { return false; }, 100ms);
        const auto repeats = std::count_if(editor.keys.begin(), editor.keys.end(), [](const ui::KeyEvent& k) { return k.repeat; });
        need(!editor.keys.empty() && editor.keys[0].text == U'b' && !editor.keys[0].repeat, "the first 'b' is not a repeat");
        need(repeats >= 8 && repeats <= 16, "about 12 repeats in 250 ms at 50 Hz: " + std::to_string(repeats));
        const auto afterRelease = editor.keys.size();
        until(window, [] { return false; }, 100ms);
        need(editor.keys.size() == afterRelease, "repeat stops on release");
        std::cout << "PASS keyboard: " << (haveXkb ? "xkbcommon keymap" : "built-in US map") << ", shift, Cell key codes, repeat at the compositor's rate ("
                  << repeats << " repeats)\n";

        // The compositor asks the window to close.
        compositor.run([&] { S.postEvent(compositor.toplevel, 1); });
        need(until(window, [&] { return !window.isOpen(); }), "a close request closes the window");
        need(!editor.visible, "the editor is told it is hidden");
        std::cout << "PASS close: xdg_toplevel.close closes the window\n";
        window.close();
        std::filesystem::remove_all(runtime);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
