// Original Cell Framework implementation; see LICENSE.
// The experimental GPU canvas against Blend2D, scene by scene. Each scene is
// drawn by both; the test reports how far apart they are and fails when the
// difference exceeds what antialiasing and rounding explain.
// CELL_GPU_CANVAS_OUT=dir writes cpu-, gpu- and diff- PNGs per scene.
#include <cell/ui.hpp>
#include "draw_target.hpp"
#include "gl_context_linux.hpp"
#include "gpu_canvas.hpp"
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// The control gallery example, compiled in as a real editor to compare.
#define main controlGalleryMain
#include "../examples/control_gallery/gallery.cpp"
#undef main

namespace ui = cell::ui;
namespace uid = cell::ui::detail;
void gpuCanvasWindow();  // gpu_canvas_window_tests.cpp

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Scene {
    const char* name;
    std::function<void(ui::Canvas&)> paint;
    // Limits: share of pixels allowed to differ by more than 8/255 and 32/255.
    double over8 = .01, over32 = .002;
};

ui::Surface& checker() {
    static ui::Surface image;
    if (image.width() == 0) {
        image.resize(16, 12);
        image.render([](ui::Canvas& c) {
            for (int y = 0; y < 12; ++y)
                for (int x = 0; x < 16; ++x) c.fill({double(x), double(y), 1, 1}, ui::Color{(x + y) % 2 ? 0xffe04030u : 0xff2050d0u});
            c.fill({4, 4, 8, 4}, ui::Color{0x8000ff00});
        });
    }
    return image;
}

std::vector<Scene> scenes() {
    using C = ui::Color;
    std::vector<Scene> list;
    list.push_back({"rectangles", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff202428});
        c.fill({10, 10, 100, 50}, C{0xffe0e0e0});
        c.fill({20.25, 70.5, 80.5, 30.25}, C{0xff40c080});
        c.fill({130.7, 12.3, 0.4, 90}, C{0xffffffff});
        c.fill({150, 20, 120, 120}, C{0x8040a0ff});
        c.fill({200, 60, 100, 100}, C{0x80ff6040});
    }});
    list.push_back({"rounded", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff181c20});
        c.rounded({12, 12, 140, 60}, 10, C{0xff3a4a58});
        c.strokeRounded({12.5, 90.5, 140, 60}, 14, C{0xffd0d8e0}, 1);
        c.strokeRounded({170, 20, 130, 70}, 20, C{0xff70e0a0}, 3.5);
        c.rounded({175, 110, 120, 70}, 35, C{0xc0ff8040});
    }});
    list.push_back({"circles", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff101418});
        c.circle({60, 60}, 40, C{0xffe0c040});
        c.strokeCircle({160, 60}, 40.5, C{0xffffffff}, 2);
        c.ellipse({210, 20, 100, 60}, C{0xff4080ff});
        c.ellipse({30, 120, 140, 60}, C{0xffff5080}, 4);
        c.circle({260.3, 150.7}, 3.2, C{0xffffffff});
    }});
    list.push_back({"lines", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff000000});
        for (int i = 0; i < 12; ++i) {
            const double a = i * 3.14159265 / 12;
            c.line({80, 100}, {80 + 70 * std::cos(a), 100 + 70 * std::sin(a)}, C{0xffffffff}, 0.5 + i * .3);
        }
        std::vector<ui::Point> wave;
        for (int i = 0; i <= 200; ++i) wave.push_back({170 + i * .7, 100 + 50 * std::sin(i * .09)});
        c.polyline(wave, C{0xff40ff80}, 1.5);
        c.polyline(std::vector<ui::Point>{{170, 20}, {220, 60}, {260, 25}, {300, 70}}, C{0xffff8040}, 6, false, false);
    }});
    list.push_back({"gradients", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff000000});
        c.gradient({10, 10, 140, 80}, C{0xff3060ff}, C{0xffff6030});
        c.gradient({10, 100, 140, 80}, C{0xffffffff}, C{0x00ffffff}, 12);
        const ui::GradientStop stops[]{{0, C{0xffffe000}}, {.5, C{0xffff2060}}, {1, C{0xff2000ff}}};
        c.gradient({170, 10, 140, 80}, stops, {170, 10}, {310, 90});
        ui::FillGeometry radial;
        radial.kind = ui::GradientKind::radial;
        radial.from = {240, 140};
        radial.to = {240, 190};
        c.fillGeometry({170, 100, 140, 90}, stops, radial, {20, 20, 20, 20});
    }});
    list.push_back({"conic", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff000000});
        const ui::GradientStop stops[]{{0, C{0xffff0000}}, {.33, C{0xff00ff00}}, {.66, C{0xff0000ff}}, {1, C{0xffff0000}}};
        ui::FillGeometry conic;
        conic.kind = ui::GradientKind::conic;
        conic.from = {160, 100};
        conic.angleRadians = .5;
        c.fillGeometry({70, 10, 180, 180}, stops, conic, {}, true);
    }, .03, .01});
    list.push_back({"text", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xfff4f4f0});
        c.text({10, 24}, "Cell Framework 0.2", 16, C{0xff101010});
        c.textWeighted({10, 52}, "Gain  -12.5 dB", 22, C{0xff204080}, 700);
        c.textMono({10, 80}, "0123456789 ABC", 13, C{0xff303030});
        c.text({10, 104}, "small text at 9 px for labels", 9, C{0xff404040});
        c.fittedText({10, 120, 300, 60}, "MIX", C{0xffc03020}, 700, -.2);
    }});
    list.push_back({"transforms", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff1c1c24});
        c.save();
        c.translate(80, 100);
        c.rotate(.4);
        c.rounded({-50, -25, 100, 50}, 8, C{0xff60a0ff});
        c.text({-40, 5}, "Rotated", 14, C{0xffffffff});
        c.restore();
        c.save();
        c.translate(170, 40);
        c.scale(1.5, .8);
        c.skew(.3, 0);
        c.strokeRounded({0, 0, 60, 60}, 10, C{0xffffc040}, 2);
        c.restore();
        c.save();
        c.clip({200, 110, 80, 60});
        c.circle({240, 140}, 50, C{0xff40ff90});
        c.restore();
        c.save();
        c.clip({20.5, 150.25, 60.5, 30.5});
        c.fill({0, 140, 120, 60}, C{0xffff4060});
        c.restore();
    }});
    list.push_back({"images", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff303030});
        c.image(checker(), {10, 10, 64, 48});
        c.image(checker(), {90, 10, 96, 72}, {0, 0, 16, 12}, true);
        c.image(checker(), {200, 10, 100, 60}, {2, 2, 10, 8}, false);
        c.tileImage(checker(), {10, 100, 300, 90}, {0, 0, 16, 12}, {24, 18}, {10, 100});
    }, .03, .01});
    list.push_back({"opacity", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff808080});
        c.save();
        c.opacity(.5);
        c.rounded({10, 10, 140, 80}, 10, C{0xffff0000});
        c.opacity(.25);
        c.circle({220, 100}, 60, C{0xff2040ff});
        c.restore();
    }});
    list.push_back({"svg icons", [](ui::Canvas& c) {
        c.fill({0, 0, 320, 200}, C{0xff202020});
        const char* icons[]{"M4 12h16M12 4v16", "M5 5L19 19M19 5L5 19", "M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0", "M4 6h16M4 12h16M4 18h10"};
        for (int i = 0; i < 4; ++i) c.svgPath(icons[i], {10 + i * 75.0, 40, 60, 60}, C{0xffe0e0e0}, 1.8);
    }});
    return list;
}

struct Difference {
    int maximum{};
    double mean{}, over8{}, over32{};
};

Difference compare(const ui::Surface& cpu, const std::vector<std::uint32_t>& gpu, int w, int h) {
    Difference d;
    std::uint64_t total = 0, count8 = 0, count32 = 0;
    for (int y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(cpu.pixels()) + y * cpu.stride());
        for (int x = 0; x < w; ++x) {
            const auto a = row[x], b = gpu[std::size_t(y) * std::size_t(w) + std::size_t(x)];
            int worst = 0;
            for (int s = 0; s < 32; s += 8) {
                const int diff = std::abs(int((a >> s) & 255) - int((b >> s) & 255));
                worst = std::max(worst, diff);
                total += std::uint64_t(diff);
            }
            d.maximum = std::max(d.maximum, worst);
            count8 += worst > 8;
            count32 += worst > 32;
        }
    }
    const double pixels = double(w) * h;
    d.mean = double(total) / (pixels * 4);
    d.over8 = count8 / pixels;
    d.over32 = count32 / pixels;
    return d;
}

void writeOutputs(const char* directory, const std::string& name, const ui::Surface& cpu, const std::vector<std::uint32_t>& gpu, int w, int h) {
    std::string file = name;
    for (auto& ch : file) if (ch == ' ') ch = '-';
    cpu.writePng(std::string(directory) + "/cpu-" + file + ".png");
    ui::Surface g, diff;
    g.setPixels(gpu, w, h);
    g.writePng(std::string(directory) + "/gpu-" + file + ".png");
    std::vector<std::uint32_t> amplified(gpu.size());
    for (int y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(cpu.pixels()) + y * cpu.stride());
        for (int x = 0; x < w; ++x) {
            const auto a = row[x], b = gpu[std::size_t(y) * std::size_t(w) + std::size_t(x)];
            int worst = 0;
            for (int s = 0; s < 32; s += 8) worst = std::max(worst, std::abs(int((a >> s) & 255) - int((b >> s) & 255)));
            const auto v = std::uint32_t(std::min(255, worst * 8));
            amplified[std::size_t(y) * std::size_t(w) + std::size_t(x)] = 0xff000000u | (v << 16) | (v << 8) | v;
        }
    }
    diff.setPixels(amplified, w, h);
    diff.writePng(std::string(directory) + "/diff-" + file + ".png");
}
// The whole control gallery editor in each of its layouts.
void galleryEditor(uid::GpuRenderer& renderer, const char* out, bool& failed) {
    cell::Engine engine(descriptor, std::make_unique<GalleryProcessor>());
    engine.prepare(48000, 256);
    Gallery editor(engine);
    for (bool touch : {false, true})
        for (bool faders : {false, true}) {
            editor.options(touch, false, faders, false);
            const int w = 1000, h = touch ? 720 : 640;
            need(renderer.resize(w, h), "resize");
            ui::Surface cpu;
            cpu.resize(w, h);
            const auto cpuStart = std::chrono::steady_clock::now();
            cpu.render([&](ui::Canvas& c) { editor.paint(c, {0, 0, double(w), double(h)}); });
            const double cpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();
            uid::GpuTarget target(renderer);
            renderer.resetStats();
            const auto gpuStart = std::chrono::steady_clock::now();
            uid::paintTarget(target, [&](ui::Canvas& c) { editor.paint(c, {0, 0, double(w), double(h)}); });
            renderer.endFrame();
            std::vector<std::uint32_t> gpu;
            renderer.readBack(gpu);
            const double gpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gpuStart).count();
            const auto d = compare(cpu, gpu, w, h);
            const bool pass = d.over8 <= .01 && d.over32 <= .003;
            failed = failed || !pass;
            const std::string name = std::string("gallery") + (touch ? "-touch" : "-pointer") + (faders ? "-faders" : "-knobs");
            std::cout << (pass ? "PASS " : "FAIL ") << std::left << std::setw(24) << name << std::fixed << std::setprecision(3) << "  mean " << d.mean
                      << "  >8: " << d.over8 * 100 << "%  >32: " << d.over32 * 100 << "%  max " << d.maximum << std::setprecision(1) << "  (cpu " << cpuMs
                      << " ms, gpu " << gpuMs << " ms; " << renderer.stats().fills << " fills, " << renderer.stats().edges << " edges)\n";
            if (out) writeOutputs(out, name, cpu, gpu, w, h);
        }
}

// Multiply and screen against their formulas. Blend2D's portable pipeline
// (BLEND2D_NO_JIT, as Cell's CI builds it) implements only source-copy and
// source-over, so it cannot be the reference here.
void blendModes(uid::GpuRenderer& renderer) {
    need(renderer.resize(64, 32), "resize");
    uid::GpuTarget target(renderer);
    uid::paintTarget(target, [](ui::Canvas& c) {
        c.fill({0, 0, 64, 32}, ui::Color{0xff808080});
        c.save(); c.blend(ui::PaintBlend::multiply); c.fill({0, 0, 32, 32}, ui::Color{0xff40ff40}); c.restore();
        c.save(); c.blend(ui::PaintBlend::screen); c.fill({32, 0, 32, 32}, ui::Color{0xff2040ff}); c.restore();
    });
    renderer.endFrame();
    std::vector<std::uint32_t> gpu;
    renderer.readBack(gpu);
    const auto channel = [](std::uint32_t p, int shift) { return int((p >> shift) & 255); };
    const auto expect = [&](std::uint32_t pixel, int r, int g, int b, const char* what) {
        const bool ok = std::abs(channel(pixel, 16) - r) <= 1 && std::abs(channel(pixel, 8) - g) <= 1 && std::abs(channel(pixel, 0) - b) <= 1;
        need(ok, std::string(what) + " gives the wrong colour");
    };
    // 0x80 = 128: multiply 128*64/255 = 32, 128*255/255 = 128; screen 128 + 32 - 128*32/255 = 144 ...
    expect(gpu[16 * 64 + 10], 32, 128, 32, "multiply");
    expect(gpu[16 * 64 + 50], 144, 160, 255, "screen");
    ui::Surface cpu;
    cpu.resize(8, 8);
    cpu.render([](ui::Canvas& c) { c.fill({0, 0, 8, 8}, ui::Color{0xff808080}); c.blend(ui::PaintBlend::multiply); c.fill({0, 0, 8, 8}, ui::Color{0xff40ff40}); });
    const bool cpuMultiplies = (*static_cast<const std::uint32_t*>(cpu.pixels()) & 0xffffff) != 0x808080;
    std::cout << "PASS blend modes: GPU multiply and screen match their formulas"
              << (cpuMultiplies ? "\n" : " (this Blend2D build ignores them: it has no JIT pipeline)\n");
}
} // namespace

int main() {
    try {
        if (!std::getenv("DISPLAY")) { std::cout << "SKIP GPU canvas: no X display\n"; return 0; }
        std::string error;
        auto context = uid::GlxContext::offscreen(nullptr, error);
        if (!context) { std::cout << "SKIP GPU canvas: " << error << '\n'; return 0; }
        // Destroyed before its context: it frees GL objects in that context.
        auto ownedRenderer = std::make_unique<uid::GpuRenderer>(context->functions());
        auto& renderer = *ownedRenderer;
        need(renderer.ready(), "renderer: " + renderer.error());
        std::cout << "INFO OpenGL renderer: " << renderer.renderer() << '\n';
        const char* out = std::getenv("CELL_GPU_CANVAS_OUT");
        bool failed = false;
        for (double scale : {1., 2.}) {
            const int w = int(320 * scale), h = int(200 * scale);
            need(renderer.resize(w, h), "resize: " + renderer.error());
            for (const auto& scene : scenes()) {
                ui::Surface cpu;
                cpu.resize(w, h);
                const auto cpuStart = std::chrono::steady_clock::now();
                cpu.render([&](ui::Canvas& c) { c.scale(scale, scale); scene.paint(c); });
                const double cpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();
                uid::GpuTarget target(renderer);
                const auto gpuStart = std::chrono::steady_clock::now();
                uid::paintTarget(target, [&](ui::Canvas& c) { c.scale(scale, scale); scene.paint(c); });
                renderer.endFrame();
                std::vector<std::uint32_t> gpu;
                renderer.readBack(gpu);
                const double gpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gpuStart).count();
                const auto d = compare(cpu, gpu, w, h);
                const bool pass = d.over8 <= scene.over8 && d.over32 <= scene.over32;
                failed = failed || !pass;
                std::cout << (pass ? "PASS " : "FAIL ") << std::left << std::setw(18) << scene.name << " x" << scale << std::fixed << std::setprecision(3)
                          << "  mean " << d.mean << "  >8: " << d.over8 * 100 << "%  >32: " << d.over32 * 100 << "%  max " << d.maximum
                          << std::setprecision(1) << "  (cpu " << cpuMs << " ms, gpu " << gpuMs << " ms)\n";
                if (out) writeOutputs(out, std::string(scene.name) + "-x" + std::to_string(int(scale)), cpu, gpu, w, h);
            }
        }
        galleryEditor(renderer, out, failed);
        blendModes(renderer);
        ownedRenderer.reset();
        context.reset();
        gpuCanvasWindow();
        return failed ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
