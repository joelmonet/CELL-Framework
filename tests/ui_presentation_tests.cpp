// Original Cell Framework implementation; see LICENSE.
// WindowPresentation contracts: dirty-region bookkeeping, partial repaint
// equivalence, and pixel-exact output from the software and GPU presenters.
#include <cell/ui.hpp>
#include "presentation.hpp"
#if defined(__linux__)
#include "presenter_glx.hpp"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#elif defined(_WIN32)
#include "presenter_d3d11.hpp"
#endif
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ui = cell::ui;
namespace detail = cell::ui::detail;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

// Deterministic scene with one region (the meter) that changes over time.
struct Scene final : ui::Editor {
    double level = 0.25;
    ui::Rect meter{300, 40, 24, 200};
    void paint(ui::Canvas& canvas, ui::Rect bounds) override {
        canvas.gradient(bounds, ui::Color{0xff1d2733}, ui::Color{0xff0b0f14});
        canvas.rounded({20.5, 20.5, 240, 120}, 9, ui::Color{0xff2a78cf});
        canvas.strokeCircle({140, 200}, 44.3, ui::Color{0xfff0b429}, 2.5);
        canvas.line({18, 260}, {270, 230.7}, ui::Color{0xccffffff}, 1.25);
        canvas.text({30, 300}, "Cell 0.2", 15, ui::Color{0xffe6edf3});
        canvas.rounded(meter, 3, ui::Color{0xff222b36});
        const double height = meter.height * level;
        canvas.gradient({meter.x + 3, meter.y + meter.height - height, meter.width - 6, height},
                        ui::Color{0xff38d36b}, ui::Color{0xffd34838}, 2);
    }
    bool pointer(const ui::PointerEvent&) override { return false; }
    ui::Point preferredSize() const noexcept override { return {360, 320}; }
};

std::vector<std::uint32_t> copyPixels(const ui::Surface& surface) {
    std::vector<std::uint32_t> pixels(std::size_t(surface.width()) * std::size_t(surface.height()));
    for (int y = 0; y < surface.height(); ++y)
        std::memcpy(pixels.data() + std::size_t(y) * std::size_t(surface.width()),
                    static_cast<const std::byte*>(surface.pixels()) + std::ptrdiff_t(y) * surface.stride(),
                    std::size_t(surface.width()) * 4);
    return pixels;
}

void dirtyRegionContracts() {
    detail::DirtyRegion region;
    region.setBounds(100, 80);
    region.add({10, 10, 20, 20});
    region.add({12, 12, 5, 5});  // contained: ignored
    need(region.rects().size() == 1, "a contained rectangle must not be stored");
    region.add({0, 0, 50, 50});  // contains the first: replaces it
    need(region.rects().size() == 1 && region.rects()[0] == detail::PixelRect{0, 0, 50, 50}, "a covering rectangle must replace what it contains");
    region.add({90, 70, 30, 30});
    need(region.bounds() == detail::PixelRect{0, 0, 100, 80}, "rectangles must be clipped to the surface");
    region.clear();
    for (int i = 0; i < 40; ++i) region.add({(i * 7) % 90, (i * 11) % 70, 6, 6});
    need(region.rects().size() <= detail::DirtyRegion::capacity, "the region must stay bounded");
    for (int i = 0; i < 40; ++i) {
        const detail::PixelRect r{(i * 7) % 90, (i * 11) % 70, 6, 6};
        bool covered = false;
        for (const auto& kept : region.rects()) covered = covered || kept.contains(detail::intersect(r, {0, 0, 100, 80}));
        need(covered, "merging must never drop an invalidated pixel");
    }
    region.setBounds(10, 10);
    need(region.empty(), "a new size must discard stale rectangles");

    const auto px = detail::devicePixels({10.25, 4.5, 3, 2}, 1.5, 200, 200);
    need(px == detail::PixelRect{14, 5, 7, 6}, "logical to device conversion must expand to whole pixels plus a margin");
    need(detail::devicePixels({-50, -50, 20, 20}, 1, 100, 100).empty(), "rectangles outside the surface are empty");
    need(detail::devicePixels({0, 0, 0, 10}, 1, 100, 100).empty(), "empty logical rectangles are empty");
    need(detail::devicePixels({std::nan(""), 0, 1, 1}, 2, 100, 100) == detail::PixelRect{0, 0, 100, 100}, "non-finite rectangles repaint everything");

    std::array<detail::PixelRect, detail::DirtyRegion::capacity> storage{};
    detail::DirtyRegion sparse;
    sparse.setBounds(1000, 1000);
    sparse.add({0, 0, 10, 10});
    sparse.add({900, 900, 10, 10});
    need(sparse.paintPlan(storage).size() == 2, "sparse rectangles must be painted separately");
    detail::DirtyRegion dense;
    dense.setBounds(100, 100);
    dense.add({0, 0, 50, 100});
    dense.add({50, 0, 50, 100});
    const auto plan = dense.paintPlan(storage);
    need(plan.size() == 1 && plan[0] == detail::PixelRect{0, 0, 100, 100}, "dense rectangles must be painted as one");
}

void partialRepaintMatchesFull(double scale) {
    Scene scene;
    const int width = int(360 * scale), height = int(320 * scale);
    ui::Surface partial, full;
    partial.resize(width, height);
    full.resize(width, height);
    const detail::PixelRect whole{0, 0, width, height};
    detail::paintRegions(partial, scene, scale, {&whole, 1});
    for (double level : {0.9, 0.1, 0.55}) {
        scene.level = level;
        detail::DirtyRegion region;
        region.setBounds(width, height);
        region.add(detail::devicePixels(scene.meter, scale, width, height));
        std::array<detail::PixelRect, detail::DirtyRegion::capacity> storage{};
        detail::paintRegions(partial, scene, scale, region.paintPlan(storage));
        detail::paintRegions(full, scene, scale, {&whole, 1});
        need(copyPixels(partial) == copyPixels(full), "a partial repaint must equal a full repaint at scale " + std::to_string(scale));
    }
}

void setVariable(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value ? value : "");
#else
    if (value) ::setenv(name, value, 1); else ::unsetenv(name);
#endif
}

void environmentOverride() {
    setVariable("CELL_UI_PRESENTER", "software");
    need(detail::resolvePresentation(ui::WindowPresentation::gpu) == ui::WindowPresentation::software, "CELL_UI_PRESENTER=software must win");
    setVariable("CELL_UI_PRESENTER", "gpu");
    need(detail::resolvePresentation(ui::WindowPresentation::automatic) == ui::WindowPresentation::gpu, "CELL_UI_PRESENTER=gpu must win");
    setVariable("CELL_UI_PRESENTER", "bogus");
    need(detail::resolvePresentation(ui::WindowPresentation::automatic) == ui::WindowPresentation::automatic, "unknown values must be ignored");
    setVariable("CELL_UI_PRESENTER", nullptr);
}

#if defined(__linux__)
// Reads the window's visible contents back through the X server, so the
// check covers the complete path to the screen for either presenter.
std::vector<std::uint32_t> screenPixels(Display* display, ::Window window, int width, int height) {
    XSync(display, False);
    auto* image = XGetImage(display, window, 0, 0, unsigned(width), unsigned(height), AllPlanes, ZPixmap);
    need(image, "the window could not be read back");
    std::vector<std::uint32_t> pixels(std::size_t(width) * std::size_t(height));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) pixels[std::size_t(y) * std::size_t(width) + std::size_t(x)] = std::uint32_t(XGetPixel(image, x, y)) & 0xffffffu;
    XDestroyImage(image);
    return pixels;
}
std::vector<std::uint32_t> rgb(std::vector<std::uint32_t> pixels) {
    for (auto& pixel : pixels) pixel &= 0xffffffu;
    return pixels;
}

bool waitFor(ui::Window& window, Display* display, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        window.poll();
        XSync(display, False);
        if (done()) return true;
    }
    return false;
}

// Uses the GLX presenter directly on a test-owned window and verifies that
// partial uploads (row length and skip offsets) land at the right texels.
bool glxPresenterUploads(Display* display) {
    const int width = 333, height = 211;  // odd sizes exercise row padding
    const auto window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, unsigned(width), unsigned(height), 0, 0, 0);
    XMapWindow(display, window);
    XSync(display, False);
    std::string failure;
    auto presenter = detail::createGlxPresenter(display, window, width, height, failure);
    if (!presenter) {
        std::cout << "SKIP GLX presenter: " << failure << '\n';
        XDestroyWindow(display, window);
        return false;
    }
    Scene scene;
    ui::Surface surface;
    surface.resize(width, height);
    const detail::PixelRect whole{0, 0, width, height};
    detail::paintRegions(surface, scene, 1, {&whole, 1});
    detail::FrameView frame{surface.pixels(), surface.stride(), width, height};
    need(presenter->present(frame, {&whole, 1}), "GLX full present failed");
    std::vector<std::uint32_t> pixels;
    int w{}, h{};
    need(presenter->readBack(pixels, w, h) && w == width && h == height, "GLX read back failed");
    need(rgb(pixels) == rgb(copyPixels(surface)), "GLX output must match the surface exactly");
    for (double level : {0.8, 0.05}) {
        scene.level = level;
        const auto dirty = detail::devicePixels(scene.meter, 1, width, height);
        detail::paintRegions(surface, scene, 1, {&dirty, 1});
        frame = {surface.pixels(), surface.stride(), width, height};
        need(presenter->present(frame, {&dirty, 1}), "GLX partial present failed");
        need(presenter->readBack(pixels, w, h), "GLX read back failed");
        need(rgb(pixels) == rgb(copyPixels(surface)), "a partial GLX upload must leave the texture equal to the surface");
    }
    need(presenter->resize(200, 120), "GLX resize failed");
    std::cout << "PASS " << presenter->name() << ": full and partial uploads are pixel exact\n";
    presenter.reset();
    XDestroyWindow(display, window);
    return true;
}

void windowPresents(Display* display, ui::WindowPresentation mode, bool expectGpu, Visual* visual = nullptr, int depth = 0) {
    // Give this pixel test a mapped host whose geometry and exposure are
    // controlled by the test, including when a window manager is running.
    const int screen = DefaultScreen(display);
    const auto root = RootWindow(display, screen);
    auto* hostVisual = visual ? visual : DefaultVisual(display, screen);
    const int hostDepth = visual ? depth : DefaultDepth(display, screen);
    XSetWindowAttributes attributes{};
    attributes.colormap = XCreateColormap(display, root, hostVisual, AllocNone);
    attributes.override_redirect = True;
    const auto parent = XCreateWindow(display, root, 0, 0, 500, 400, 0, hostDepth, InputOutput, hostVisual,
                                      CWColormap | CWBorderPixel | CWBackPixel | CWOverrideRedirect, &attributes);
    XMapWindow(display, parent);
    XSync(display, False);
    Scene scene;
    ui::Window window(scene);
    window.setPresentation(mode);
    need(window.open(parent, 360, 320), "window open failed");
    window.show(true);
    const auto stats = [&] { return window.presentationStats(); };
    need(waitFor(window, display, [&] { return stats().frames > 0; }), "the window never presented a frame");
    const auto first = stats();
    need(first.gpu == expectGpu, "unexpected presenter: " + first.backend + (first.fallbackReason.empty() ? "" : " (" + first.fallbackReason + ")"));

    ui::Surface reference;
    reference.resize(360, 320);
    const detail::PixelRect whole{0, 0, 360, 320};
    detail::paintRegions(reference, scene, 1, {&whole, 1});
    need(screenPixels(display, window.nativeHandle(), 360, 320) == rgb(copyPixels(reference)), first.backend + " full frame differs from the surface");

    scene.level = 0.95;
    scene.invalidateRegion(scene.meter);
    const auto before = stats().frames;
    need(waitFor(window, display, [&] { return stats().frames > before; }), "a region invalidation did not present");
    const auto after = stats();
    need(after.partialFrames >= 1, "a region invalidation must present a partial frame");
    need(after.lastPresentedPixels < 360u * 320u / 4, "a partial frame must present only the dirty area");
    detail::paintRegions(reference, scene, 1, {&whole, 1});
    need(screenPixels(display, window.nativeHandle(), 360, 320) == rgb(copyPixels(reference)), after.backend + " partial frame differs from a full repaint");
    std::cout << "PASS window presenter " << after.backend << (visual ? " in an ARGB32 host" : "")
              << ": frames " << after.frames << ", partial " << after.partialFrames
              << ", last " << after.lastPresentedPixels << " px, paint " << after.lastPaintMilliseconds
              << " ms, present " << after.lastPresentMilliseconds << " ms\n";
    window.close();
    XDestroyWindow(display, parent);
    XFreeColormap(display, attributes.colormap);
}
#endif

#if defined(_WIN32)
HWND hostWindow(int width, int height) {
    return CreateWindowExW(0, L"STATIC", L"Cell presentation test", WS_POPUP | WS_VISIBLE, 0, 0, width, height,
                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

// Direct3D presenter on a test-owned window: partial uploads must land at
// the right texels (row pitch and box offsets).
bool d3d11PresenterUploads() {
    const int width = 333, height = 211;
    const auto window = hostWindow(width, height);
    need(window != nullptr, "could not create the Direct3D test window");
    std::string failure;
    auto presenter = detail::createD3D11Presenter(window, width, height, failure);
    if (!presenter) {
        std::cout << "SKIP Direct3D 11 presenter: " << failure << '\n';
        DestroyWindow(window);
        return false;
    }
    Scene scene;
    ui::Surface surface;
    surface.resize(width, height);
    const detail::PixelRect whole{0, 0, width, height};
    detail::paintRegions(surface, scene, 1, {&whole, 1});
    detail::FrameView frame{surface.pixels(), surface.stride(), width, height};
    need(presenter->present(frame, {&whole, 1}), "Direct3D full present failed");
    std::vector<std::uint32_t> pixels;
    int w{}, h{};
    need(presenter->readBack(pixels, w, h) && w == width && h == height, "Direct3D read back failed");
    need(pixels == copyPixels(surface), "the Direct3D frame texture must match the surface exactly");
    for (double level : {0.8, 0.05}) {
        scene.level = level;
        const auto dirty = detail::devicePixels(scene.meter, 1, width, height);
        detail::paintRegions(surface, scene, 1, {&dirty, 1});
        frame = {surface.pixels(), surface.stride(), width, height};
        need(presenter->present(frame, {&dirty, 1}), "Direct3D partial present failed");
        need(presenter->readBack(pixels, w, h), "Direct3D read back failed");
        need(pixels == copyPixels(surface), "a partial Direct3D upload must leave the texture equal to the surface");
    }
    need(presenter->resize(200, 120), "Direct3D resize failed");
    std::cout << "PASS " << presenter->name() << ": full and partial uploads are pixel exact\n";
    presenter.reset();
    DestroyWindow(window);
    return true;
}

void pump(ui::Window& window) {
    window.poll();
    UpdateWindow(reinterpret_cast<HWND>(window.nativeHandle()));
    window.poll();
}

void windowPresents(ui::WindowPresentation mode, bool expectGpu) {
    const auto parent = hostWindow(500, 400);
    need(parent != nullptr, "could not create the host window");
    Scene scene;
    ui::Window window(scene);
    window.setPresentation(mode);
    need(window.open(std::uintptr_t(parent), 360, 320), "window open failed");
    window.show(true);
    for (int i = 0; i < 50 && window.presentationStats().frames == 0; ++i) { pump(window); Sleep(10); }
    const auto first = window.presentationStats();
    need(first.frames > 0, "the window never presented a frame");
    need(first.gpu == expectGpu, "unexpected presenter: " + first.backend + (first.fallbackReason.empty() ? "" : " (" + first.fallbackReason + ")"));
    scene.level = 0.95;
    scene.invalidateRegion(scene.meter);
    for (int i = 0; i < 50 && window.presentationStats().frames == first.frames; ++i) { pump(window); Sleep(10); }
    const auto after = window.presentationStats();
    need(after.partialFrames >= 1, "a region invalidation must present a partial frame");
    need(after.lastPresentedPixels < 360u * 320u / 4, "a partial frame must present only the dirty area");
    std::cout << "PASS window presenter " << after.backend << ": frames " << after.frames << ", partial " << after.partialFrames
              << ", last " << after.lastPresentedPixels << " px, paint " << after.lastPaintMilliseconds
              << " ms, present " << after.lastPresentMilliseconds << " ms\n";
    window.close();
    DestroyWindow(parent);
}
#endif
} // namespace

int main() {
    try {
        dirtyRegionContracts();
        partialRepaintMatchesFull(1.0);
        partialRepaintMatchesFull(1.5);
        partialRepaintMatchesFull(2.0);
        environmentOverride();
        std::cout << "PASS presentation contracts: dirty regions and partial repaint equivalence\n";
#if defined(__linux__)
        Display* display = XOpenDisplay(nullptr);
        if (!display) {
            std::cout << "SKIP native presenters: no X display\n";
            return 0;
        }
        const bool gl = glxPresenterUploads(display);
        windowPresents(display, ui::WindowPresentation::software, false);
        windowPresents(display, ui::WindowPresentation::automatic, gl);
        XVisualInfo argb{};
        if (XMatchVisualInfo(display, DefaultScreen(display), 32, TrueColor, &argb)) {
            windowPresents(display, ui::WindowPresentation::software, false, argb.visual, argb.depth);
            windowPresents(display, ui::WindowPresentation::automatic, gl, argb.visual, argb.depth);
        }
        XCloseDisplay(display);
#elif defined(_WIN32)
        const bool d3d = d3d11PresenterUploads();
        windowPresents(ui::WindowPresentation::software, false);
        windowPresents(ui::WindowPresentation::automatic, d3d);
        ui::shutdownNativePlatformServices();
#endif
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
