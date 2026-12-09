// Original Cell Framework implementation; see LICENSE.
// Part of cell_gpu_canvas_tests: a native window drawn by the GPU canvas
// (CELL_UI_CANVAS=gpu), read back from the X server and compared with
// Blend2D after a first frame, a layer refresh and a partial repaint.
#include <cell/ui.hpp>
#include "presentation.hpp"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace ui = cell::ui;
namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
// A native window with CELL_UI_CANVAS=gpu, read back from the X server.
struct Scope final : ui::Editor {
    double level = .3;
    int paints{};
    std::vector<ui::LayerInfo> list{{7, {250, 20, 40, 160}}};
    void paint(ui::Canvas& c, ui::Rect b) override {
        ++paints;
        c.gradient(b, ui::Color{0xff283848}, ui::Color{0xff101418});
        c.rounded({20, 20, 200, 100}, 12, ui::Color{0xff3a5a78});
        c.text({30, 60}, "GPU canvas", 20, ui::Color{0xffffffff});
        c.strokeCircle({120, 150}, 30, ui::Color{0xffffd040}, 3);
    }
    bool pointer(const ui::PointerEvent&) override { return false; }
    std::span<const ui::LayerInfo> layers() const noexcept override { return list; }
    void paintLayer(std::uint32_t, ui::Canvas& c, ui::Rect b) override {
        c.rounded({b.x, b.y + b.height * (1 - level), b.width, b.height * level}, 3, ui::Color{0xff40e080});
    }
    ui::Point preferredSize() const noexcept override { return {320, 200}; }
};

void compareWindow(Display* display, ui::Window& window, Scope& editor, const std::string& step) {
    const int w = 320, h = 200;
    XSync(display, False);
    auto* image = XGetImage(display, window.nativeHandle(), 0, 0, w, h, AllPlanes, ZPixmap);
    need(image != nullptr, "window readback failed");
    std::vector<std::uint32_t> screen(std::size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) screen[std::size_t(y) * w + std::size_t(x)] = 0xff000000u | std::uint32_t(XGetPixel(image, x, y) & 0xffffff);
    XDestroyImage(image);
    ui::Surface cpu;
    cpu.resize(w, h);
    const int paints = editor.paints;
    cpu.render([&](ui::Canvas& c) { ui::paintWithLayers(c, editor, {0, 0, double(w), double(h)}); });
    editor.paints = paints;
    std::size_t over8 = 0, over32 = 0;
    int maximum = 0;
    for (int y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(cpu.pixels()) + y * cpu.stride());
        for (int x = 0; x < w; ++x) {
            int worst = 0;
            for (int s = 0; s < 24; s += 8) worst = std::max(worst, std::abs(int((row[x] >> s) & 255) - int((screen[std::size_t(y) * w + std::size_t(x)] >> s) & 255)));
            maximum = std::max(maximum, worst);
            over8 += worst > 8;
            over32 += worst > 32;
        }
    }
    const double pixels = double(w) * h;
    const bool pass = over8 / pixels <= .01 && over32 / pixels <= .002;
    std::cout << (pass ? "PASS " : "FAIL ") << "window " << step << std::fixed << std::setprecision(3) << ": >8: " << over8 / pixels * 100 << "%  max " << maximum << '\n';
    need(pass, "the window differs from a Blend2D render after " + step);
}

void run() {
    Display* display = XOpenDisplay(nullptr);
    if (!display) return;
    ::setenv("CELL_UI_CANVAS", "gpu", 1);
    Scope editor;
    ui::Window window(editor);
    need(window.open(0, 320, 200), "window open failed");
    window.show(true);
    const auto pump = [&](int frames) { for (int i = 0; i < frames; ++i) { window.poll(); std::this_thread::sleep_for(std::chrono::milliseconds(17)); } };
    pump(10);
    const auto stats = window.presentationStats();
    ::unsetenv("CELL_UI_CANVAS");
    need(stats.backend.rfind("OpenGL canvas", 0) == 0, "the window uses the GPU canvas: " + stats.backend + " " + stats.fallbackReason);
    compareWindow(display, window, editor, "first frame");
    editor.level = .85;
    editor.refreshLayer(7);
    pump(3);
    need(window.presentationStats().layerOnlyFrames >= 1, "a layer refresh repaints only the layer's rectangle");
    compareWindow(display, window, editor, "layer refresh");
    editor.invalidateRegion({20, 20, 200, 100});
    pump(3);
    compareWindow(display, window, editor, "partial repaint");
    window.close();
    XCloseDisplay(display);
    std::cout << "PASS native window: " << stats.backend << " presents the editor\n";
}

} // namespace

void gpuCanvasWindow() { run(); }
