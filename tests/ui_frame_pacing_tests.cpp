// Original Cell Framework implementation; see LICENSE.
// Frame pacing: rate selection from the display refresh and the window's
// limit, early-call tolerance, and (on Linux) a native window polled far
// more often than its frame rate.
#include <cell/ui.hpp>
#include "presentation.hpp"
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if defined(__linux__)
#include <X11/Xlib.h>
#include <dlfcn.h>
#endif

namespace ui = cell::ui;
namespace detail = cell::ui::detail;
using clock_type = std::chrono::steady_clock;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

void rates() {
    detail::FramePacing p;
    need(p.rate() == 60 && p.intervalMilliseconds() == 17, "unknown refresh: 60 Hz");
    p.refresh = 144;
    need(p.rate() == 60, "the default limit is 60");
    p.limit = 0;
    need(p.rate() == 144 && p.intervalMilliseconds() == 7, "no limit follows the display");
    p.refresh = 360;
    need(p.rate() == 240, "at most 240");
    p.refresh = 50;
    p.limit = 120;
    need(p.rate() == 50 && p.intervalMilliseconds() == 20, "a 50 Hz display");
    p.limit = 5;
    need(p.rate() == 15, "at least 15");
    p.refresh = 1;
    p.limit = 60;
    need(p.rate() == 60, "nonsense refresh values are ignored");

    detail::FramePacing timer;
    const auto start = clock_type::now();
    need(timer.due(start), "the first frame is due");
    need(!timer.due(start + std::chrono::milliseconds(5)), "too soon");
    // A 60 Hz host timer that fires a little early still gets every frame.
    need(timer.due(start + std::chrono::microseconds(15000)), "slightly early calls count");
    // Polled every millisecond for a second: exactly the rate, not more.
    detail::FramePacing fast;
    int frames = 0;
    for (int ms = 0; ms < 1000; ++ms) frames += fast.due(start + std::chrono::milliseconds(ms));
    need(frames == 60 || frames == 61, "1 ms polls give 60 frames: " + std::to_string(frames));
    // A host timer of 33 ms against a 60 Hz target: a frame on every call.
    detail::FramePacing slow;
    frames = 0;
    for (int ms = 0; ms < 990; ms += 33) frames += slow.due(start + std::chrono::milliseconds(ms));
    need(frames == 30, "a slower host gets a frame per call: " + std::to_string(frames));
    std::cout << "PASS rates: display refresh, limit, bounds and timer jitter\n";
}

#if defined(__linux__)
struct Counter final : ui::Editor {
    int ticks{};
    void paint(ui::Canvas& c, ui::Rect b) override { c.fill(b, ui::Color{0xff202020}); }
    bool pointer(const ui::PointerEvent&) override { return false; }
    bool tick() override { ++ticks; return false; }
};

// Gives a virtual X server (Xvfb) a 75 Hz mode through XRandR and restores
// the original afterwards. Refuses unless the current mode has no pixel
// clock, which only virtual servers report, so a real monitor is never touched.
namespace rr {
using RRCrtc = XID; using RRMode = XID; using RROutput = XID;
struct ModeInfo { RRMode id; unsigned width, height; unsigned long dotClock; unsigned hSyncStart, hSyncEnd, hTotal, hSkew, vSyncStart, vSyncEnd, vTotal; char* name; unsigned nameLength; unsigned long modeFlags; };
struct Resources { Time timestamp, configTimestamp; int ncrtc; RRCrtc* crtcs; int noutput; RROutput* outputs; int nmode; ModeInfo* modes; };
struct Crtc { Time timestamp; int x, y; unsigned width, height; RRMode mode; unsigned short rotation; int noutput; RROutput* outputs; unsigned short rotations; int npossible; RROutput* possible; };
struct VirtualMode {
    Display* display{};
    void* library{};
    Resources* (*resources)(Display*, ::Window){};
    void (*freeResources)(Resources*){};
    Crtc* (*crtc)(Display*, Resources*, RRCrtc){};
    void (*freeCrtc)(Crtc*){};
    RRMode (*create)(Display*, ::Window, ModeInfo*){};
    void (*addMode)(Display*, RROutput, RRMode){};
    void (*deleteOutputMode)(Display*, RROutput, RRMode){};
    void (*destroyMode)(Display*, RRMode){};
    int (*setCrtc)(Display*, Resources*, RRCrtc, Time, int, int, RRMode, unsigned short, RROutput*, int){};
    RRMode original{}, added{};
    RROutput output{};
    std::vector<RROutput> outputs;
    unsigned short rotation{};
    bool active{};
    explicit VirtualMode(Display* d) : display(d) {
        library = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!library) return;
        const auto load = [&](auto& f, const char* name) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(library, name)); return f != nullptr; };
        if (!(load(resources, "XRRGetScreenResourcesCurrent") && load(freeResources, "XRRFreeScreenResources") && load(crtc, "XRRGetCrtcInfo") &&
              load(freeCrtc, "XRRFreeCrtcInfo") && load(create, "XRRCreateMode") && load(addMode, "XRRAddOutputMode") &&
              load(deleteOutputMode, "XRRDeleteOutputMode") && load(destroyMode, "XRRDestroyMode") && load(setCrtc, "XRRSetCrtcConfig"))) return;
        const auto root = DefaultRootWindow(display);
        auto* r = resources(display, root);
        if (!r || r->ncrtc < 1 || r->noutput < 1) { if (r) freeResources(r); return; }
        auto* c = crtc(display, r, r->crtcs[0]);
        bool virtualServer = false;
        for (int i = 0; c && i < r->nmode; ++i) if (r->modes[i].id == c->mode) virtualServer = r->modes[i].dotClock == 0;
        if (c && virtualServer && c->noutput > 0) {
            original = c->mode; rotation = c->rotation; outputs.assign(c->outputs, c->outputs + c->noutput); output = outputs[0];
            // Same size as now, 75 Hz: pixel clock / (htotal * vtotal).
            ModeInfo m{};
            m.width = c->width; m.height = c->height; m.hTotal = c->width + 400; m.vTotal = c->height + 40;
            m.hSyncStart = c->width + 16; m.hSyncEnd = c->width + 160; m.vSyncStart = c->height + 1; m.vSyncEnd = c->height + 4;
            m.dotClock = (unsigned long)(75.0 * m.hTotal * m.vTotal);
            char name[] = "cell-test-75";
            m.name = name; m.nameLength = sizeof name - 1;
            added = create(display, root, &m);
            if (added) {
                addMode(display, output, added);
                active = setCrtc(display, r, r->crtcs[0], CurrentTime, c->x, c->y, added, rotation, outputs.data(), int(outputs.size())) == 0;
            }
        }
        if (c) freeCrtc(c);
        freeResources(r);
        XSync(display, False);
    }
    ~VirtualMode() {
        if (!added) return;
        auto* r = resources(display, DefaultRootWindow(display));
        if (r && active) setCrtc(display, r, r->crtcs[0], CurrentTime, 0, 0, original, rotation, outputs.data(), int(outputs.size()));
        if (r) freeResources(r);
        deleteOutputMode(display, output, added);
        destroyMode(display, added);
        XSync(display, False);
    }
};
} // namespace rr

void displayRate() {
    Display* display = XOpenDisplay(nullptr);
    if (!display) return;
    {
        rr::VirtualMode mode(display);
        if (!mode.active) { std::cout << "SKIP refresh detection: not a virtual X server with XRandR modes\n"; XCloseDisplay(display); return; }
        Counter editor;
        ui::Window window(editor);
        need(window.open(0, 200, 120), "open failed");
        window.show(true);
        window.setFrameRateLimit(0);
        const auto stats = window.presentationStats();
        need(std::abs(stats.displayRefreshRate - 75) < .1, "the monitor's 75 Hz mode is read: " + std::to_string(stats.displayRefreshRate));
        need(std::abs(stats.targetFrameRate - 75) < .1 && window.frameInterval() == 13, "with no limit the window follows the display");
        window.setFrameRateLimit(60);
        need(window.presentationStats().targetFrameRate == 60, "the limit still applies");
        window.close();
    }
    XCloseDisplay(display);
    std::cout << "PASS refresh detection: XRandR mode rate read for the window's monitor\n";
}

void window() {
    Display* display = XOpenDisplay(nullptr);
    if (!display) { std::cout << "SKIP window: no X display\n"; return; }
    XCloseDisplay(display);
    Counter editor;
    ui::Window window(editor);
    need(window.open(0, 200, 120), "open failed");
    window.show(true);
    const auto stats = window.presentationStats();
    std::cout << "INFO X server reports " << stats.displayRefreshRate << " Hz; target " << stats.targetFrameRate << " fps\n";
    need(stats.targetFrameRate > 0, "the target rate is reported");
    for (double limit : {20., 50.}) {
        window.setFrameRateLimit(limit);
        need(window.frameInterval() == int(1000 / std::min(limit, stats.displayRefreshRate >= 15 ? stats.displayRefreshRate : 60) + .5),
             "frameInterval follows the limit");
        window.poll();
        const int before = editor.ticks;
        const auto start = clock_type::now();
        // A host polling every 2 ms must not get more frames than the limit.
        while (clock_type::now() - start < std::chrono::milliseconds(1000)) {
            window.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const int frames = editor.ticks - before;
        const double expected = std::min(limit, window.presentationStats().targetFrameRate);
        std::cout << "INFO limit " << limit << ": " << frames << " frames in one second of 2 ms polls\n";
        // The upper bound is the property; the lower one only shows frames keep
        // coming (a loaded CI machine can miss polls).
        need(frames <= int(expected * 1.05) + 2 && frames >= int(expected * .5), "frames follow the limit: " + std::to_string(frames));
    }
    window.close();
    std::cout << "PASS window: frequent polls are paced to the frame rate\n";
}
#endif
} // namespace

int main() {
    try {
        rates();
#if defined(__linux__)
        window();
        displayRate();
#endif
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
