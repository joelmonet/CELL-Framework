// Original Cell Framework implementation; see LICENSE.
// Layers: after every kind of update the composited surface must equal a
// fresh full render, and layer-only updates must not call Editor::paint.
// On Linux the native window is checked as well.
#include <cell/ui.hpp>
#include <cell/widgets/component.hpp>
#include "presentation.hpp"
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#if defined(__linux__)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <chrono>
#include <thread>
#endif

namespace ui = cell::ui;
namespace detail = cell::ui::detail;

namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

constexpr std::uint32_t meter = 1, wave = 2, badge = 3;

struct Metering final : ui::Editor {
    int paints{};
    std::uint32_t background = 0xff203040;
    double level = .3;
    double phase{};
    bool withBadge{};
    ui::Rect meterBounds{20.25, 10.5, 30, 120};  // fractional on purpose
    std::vector<ui::LayerInfo> list;
    void rebuild() {
        list = {{meter, meterBounds}, {wave, {70, 20, 200, 90}}};
        if (withBadge) list.push_back({badge, {40, 40, 50, 30}});  // overlaps the meter
    }
    Metering() { rebuild(); }
    void paint(ui::Canvas& canvas, ui::Rect bounds) override {
        ++paints;
        canvas.gradient(bounds, ui::Color{background}, ui::Color{0xff101418});
        canvas.strokeRounded({meterBounds.x - 2, meterBounds.y - 2, meterBounds.width + 4, meterBounds.height + 4}, 3, ui::Color{0xff8090a0}, 1);
    }
    bool pointer(const ui::PointerEvent&) override { return false; }
    std::span<const ui::LayerInfo> layers() const noexcept override { return list; }
    void paintLayer(std::uint32_t id, ui::Canvas& canvas, ui::Rect b) override {
        if (id == meter) {
            // Translucent, so a layer that drew over its own last frame would darken.
            const double h = b.height * level;
            canvas.rounded({b.x, b.y + b.height - h, b.width, h}, 2, ui::Color{0xa040e080});
        } else if (id == wave) {
            std::vector<ui::Point> points;
            for (int i = 0; i <= 100; ++i)
                points.push_back({b.x + b.width * i / 100, b.y + b.height / 2 + std::sin(phase + i * .2) * b.height * .4});
            canvas.polyline(points, ui::Color{0xc0f0d060}, 1.5);
        } else if (id == badge) {
            canvas.rounded(b, 6, ui::Color{0x80ff4060});
        }
    }
};

struct Rig {
    Metering editor;
    ui::Surface surface;
    detail::LayerCompositor compositor;
    double scale;
    int width, height;
    explicit Rig(double s) : scale(s), width(int(320 * s)), height(int(150 * s)) { surface.resize(width, height); }
    detail::LayerCompositor::Result frame(std::span<const detail::PixelRect> rects, std::vector<detail::PixelRect>* presented = nullptr) {
        detail::DirtyRegion changed;
        changed.setBounds(width, height);
        const auto result = compositor.paint(surface, editor, scale, rects, changed);
        if (presented) presented->assign(changed.rects().begin(), changed.rects().end());
        return result;
    }
    detail::LayerCompositor::Result full() {
        const detail::PixelRect whole{0, 0, width, height};
        return frame({&whole, 1});
    }
    void matchesReference(const std::string& step) {
        const int paints = editor.paints;
        ui::Surface reference;
        reference.resize(width, height);
        reference.render([&](ui::Canvas& canvas) {
            canvas.scale(scale, scale);
            ui::paintWithLayers(canvas, editor, {0, 0, width / scale, height / scale});
        });
        editor.paints = paints;
        std::size_t differ = 0;
        for (int y = 0; y < height; ++y) {
            const auto* a = static_cast<const std::uint8_t*>(surface.pixels()) + y * surface.stride();
            const auto* b = static_cast<const std::uint8_t*>(reference.pixels()) + y * reference.stride();
            for (int x = 0; x < width * 4; ++x) differ += std::abs(int(a[x]) - int(b[x])) > 1;
        }
        need(differ == 0, step + ": " + std::to_string(differ) + " channel values differ from a full render");
    }
};

void compositing(double scale) {
    const std::string at = " at scale " + std::to_string(scale);
    Rig rig(scale);
    auto result = rig.full();
    need(result.painted && result.layersDrawn == 2 && rig.editor.paints == 1, "first frame paints and draws both layers" + at);
    rig.matchesReference("first frame" + at);

    // Layer-only updates: no editor paint, only the layer's pixels change.
    for (int i = 0; i < 6; ++i) {
        rig.editor.level = .1 + .15 * i;
        rig.editor.refreshLayer(meter);
        std::vector<detail::PixelRect> presented;
        result = rig.frame({}, &presented);
        need(!result.painted && result.layersDrawn == 1 && rig.editor.paints == 1, "a meter refresh draws only the meter" + at);
        const auto device = detail::layerPixels(rig.editor.meterBounds, scale, rig.width, rig.height);
        need(presented.size() == 1 && presented[0] == device, "only the meter rectangle is presented" + at);
    }
    rig.matchesReference("after repeated translucent meter refreshes" + at);
    rig.editor.phase = 1.3;
    rig.editor.refreshLayer(wave);
    rig.editor.refreshLayer(wave);
    result = rig.frame({});
    need(result.layersDrawn == 1, "repeated refreshes of one layer draw it once" + at);
    rig.matchesReference("waveform refresh" + at);

    // The editor repaints part of the background under the meter. The
    // reference repeats the same sequence without layers, then draws them.
    const auto oldBackground = rig.editor.background;
    rig.full();
    rig.editor.background = 0xff503020;
    const auto partial = detail::devicePixels({10, 60, 40, 30}, scale, rig.width, rig.height);
    result = rig.frame({&partial, 1});
    need(result.painted && result.layersDrawn == 1, "a repaint under a layer redraws that layer" + at);
    const auto mixed = [&](const std::string& step) {
        const auto newBackground = rig.editor.background;
        const int paints = rig.editor.paints;
        ui::Surface reference;
        reference.resize(rig.width, rig.height);
        rig.editor.background = oldBackground;
        const detail::PixelRect whole{0, 0, rig.width, rig.height};
        detail::paintRegions(reference, rig.editor, scale, {&whole, 1});
        rig.editor.background = newBackground;
        detail::paintRegions(reference, rig.editor, scale, {&partial, 1});
        reference.render([&](ui::Canvas& canvas) {
            canvas.scale(scale, scale);
            for (const auto& layer : rig.editor.layers()) {
                canvas.save(); canvas.clip(layer.bounds); rig.editor.paintLayer(layer.id, canvas, layer.bounds); canvas.restore();
            }
        });
        rig.editor.paints = paints;
        std::size_t differ = 0;
        for (int y = 0; y < rig.height; ++y) {
            const auto* a = static_cast<const std::uint8_t*>(rig.surface.pixels()) + y * rig.surface.stride();
            const auto* b = static_cast<const std::uint8_t*>(reference.pixels()) + y * reference.stride();
            for (int x = 0; x < rig.width * 4; ++x) differ += std::abs(int(a[x]) - int(b[x])) > 1;
        }
        need(differ == 0, step + at + ": " + std::to_string(differ) + " channel values differ");
    };
    mixed("partial background repaint under the meter");
    // A later refresh must use the saved background with the new part in it.
    rig.editor.level = .77;
    rig.editor.refreshLayer(meter);
    result = rig.frame({});
    need(!result.painted, "refresh after a partial repaint is layer-only" + at);
    mixed("meter refresh over a partly repainted background");
    rig.editor.background = oldBackground;
    rig.full();
    rig.matchesReference("full repaint" + at);

    // Overlapping layers redraw together.
    rig.editor.withBadge = true;
    rig.editor.rebuild();
    result = rig.frame({});
    need(result.painted && result.layersDrawn == 3, "a new layer list repaints everything once" + at);
    rig.matchesReference("layer added" + at);
    rig.editor.level = .5;
    rig.editor.refreshLayer(meter);
    result = rig.frame({});
    // The badge overlaps the meter and the waveform, so all three redraw.
    need(!result.painted && result.layersDrawn == 3, "overlapping layers redraw together" + at);
    rig.matchesReference("overlapping refresh" + at);
    rig.editor.refreshLayer(badge);
    rig.frame({});
    rig.matchesReference("badge refresh" + at);

    // Moving a layer repaints once; no trace is left at the old place.
    rig.editor.meterBounds.x += 7;
    rig.editor.rebuild();
    result = rig.frame({});
    need(result.painted, "moved bounds repaint" + at);
    rig.matchesReference("layer moved" + at);

    // Removing every layer.
    rig.editor.list.clear();
    result = rig.frame({});
    need(result.painted && result.layersDrawn == 0, "removing the layers repaints" + at);
    rig.matchesReference("layers removed" + at);
    rig.editor.refreshLayer(meter);
    result = rig.frame({});
    need(!result.painted && result.layersDrawn == 0, "refreshing a removed layer does nothing" + at);
}

namespace w = cell::ui::widgets;
struct Backdrop final : w::Component {
    int paints{};
    w::Colour colour{0xff283038};
    void paint(w::Graphics& g) override { ++paints; g.fillAll(colour); }
};
struct Bar final : w::Component {
    int paints{};
    float level = .25f;
    void paint(w::Graphics& g) override {
        ++paints;
        g.setColour(w::Colour{0xb060e0a0});
        const float h = float(getHeight()) * level;
        g.fillRect(w::Rectangle<float>{0.f, float(getHeight()) - h, float(getWidth()), h});
    }
};

void widgetLayers() {
    Backdrop root, strip;
    Bar bar;
    strip.colour = w::Colour{0xff404850};
    root.addAndMakeVisible(strip);
    strip.setBounds(30, 20, 80, 140);
    strip.addAndMakeVisible(bar);
    bar.setBounds(10, 10, 24, 120);
    bar.setPaintsAsLayer(true);
    w::WidgetHost host(root);
    ui::Surface surface;
    const int width = 300, height = 200;
    surface.resize(width, height);
    detail::LayerCompositor compositor;
    const auto frame = [&](std::span<const detail::PixelRect> rects) {
        host.tick();
        detail::DirtyRegion changed;
        changed.setBounds(width, height);
        return compositor.paint(surface, host, 1, rects, changed);
    };
    const auto matches = [&](const std::string& step) {
        ui::Surface reference;
        reference.resize(width, height);
        reference.render([&](ui::Canvas& canvas) { ui::paintWithLayers(canvas, host, {0, 0, double(width), double(height)}); });
        need(std::memcmp(surface.pixels(), reference.pixels(), std::size_t(reference.stride()) * height) == 0, "widgets: " + step);
    };
    const detail::PixelRect whole{0, 0, width, height};
    auto result = frame({&whole, 1});
    result = frame({});  // the first tick ran before the root had its size
    need(host.layers().size() == 1 && host.layers()[0].bounds.x == 40 && host.layers()[0].bounds.y == 30, "the bar is a layer at its root position");
    frame({&whole, 1});
    matches("first frame");
    const int rootPaints = root.paints, stripPaints = strip.paints;
    for (int i = 0; i < 4; ++i) {
        bar.level = .2f + .2f * float(i);
        bar.repaint();
        need(!host.tick(), "a layer repaint does not mark the editor dirty");
        result = frame({});
        need(!result.painted && result.layersDrawn == 1, "a bar repaint redraws only the bar");
    }
    need(root.paints == rootPaints && strip.paints == stripPaints, "the backdrop is not repainted for the bar");
    matches("after bar repaints");
    // Clipped by its parent: a bar extending past the strip is cut at the strip.
    bar.setBounds(60, 100, 40, 80);
    frame({});
    need(host.layers()[0].bounds.width == 20 && host.layers()[0].bounds.height == 40, "the layer is clipped by its ancestors");
    matches("clipped by the parent");
    bar.setVisible(false);
    result = frame({});
    need(result.painted && host.layers().empty(), "hiding the layer repaints without it");
    matches("hidden");
    bar.setVisible(true);
    bar.setPaintsAsLayer(false);
    frame({&whole, 1});
    need(host.layers().empty(), "turning the layer off");
    matches("plain component again");
    std::cout << "PASS widgets: Component::setPaintsAsLayer meters repaint without the editor, clipped by ancestors\n";
}

#if defined(__linux__)
void nativeWindow() {
    Display* display = XOpenDisplay(nullptr);
    if (!display) { std::cout << "SKIP native window: no X display\n"; return; }
    for (auto mode : {ui::WindowPresentation::software, ui::WindowPresentation::gpu}) {
        Metering editor;
        ui::Window window(editor);
        window.setPresentation(mode);
        need(window.open(0, 320, 150), "window open failed");
        window.show(true);
        const auto pump = [&](int frames) {
            for (int i = 0; i < frames; ++i) { window.poll(); std::this_thread::sleep_for(std::chrono::milliseconds(16)); }
        };
        pump(10);
        const int paints = editor.paints;
        const auto before = window.presentationStats();
        editor.level = .9;
        for (int i = 0; i < 5; ++i) { editor.refreshLayer(meter); pump(2); }
        const auto after = window.presentationStats();
        need(editor.paints == paints, "layer refreshes in a window do not call paint");
        need(after.layerOnlyFrames >= before.layerOnlyFrames + 5 && after.layerPaints >= before.layerPaints + 5,
             "the window counts layer-only frames");
        need(after.lastPresentedPixels <= std::uint64_t(32 * 122), "a layer-only frame presents only the meter");
        // The meter's top is now near y = 10.5 + 120 * 0.1; a pixel inside the bar is green.
        XSync(display, False);
        auto* image = XGetImage(display, window.nativeHandle(), 35, 120, 1, 1, AllPlanes, ZPixmap);
        need(image != nullptr, "readback failed");
        const auto pixel = XGetPixel(image, 0, 0);
        XDestroyImage(image);
        const int green = int((pixel >> 8) & 255), red = int((pixel >> 16) & 255);
        need(green > red + 40, "the refreshed meter is on screen (pixel " + std::to_string(pixel) + ")");
        std::cout << "PASS native window (" << after.backend << "): layer refreshes present " << after.lastPresentedPixels
                  << " pixels without repainting the editor\n";
        window.close();
    }
    XCloseDisplay(display);
}
#endif

// A freshly sized surface is transparent, including after its memory was
// previously painted and released (baked artwork relies on this).
void freshSurfacesAreTransparent() {
    for (int round = 0; round < 3; ++round) {
        {
            cell::ui::Surface dirty;
            dirty.resize(96, 64);
            dirty.render([](cell::ui::Canvas& c) { c.fill({0, 0, 96, 64}, cell::ui::Color(0xffff00ff)); });
        }
        cell::ui::Surface fresh;
        fresh.resize(96, 64);
        for (int y = 0; y < 64; ++y) {
            const auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(fresh.pixels()) + y * fresh.stride());
            for (int x = 0; x < 96; ++x)
                if (row[x] != 0) throw std::runtime_error("resized surface exposed stale pixels");
        }
    }
}
} // namespace

int main() {
    try {
        for (double scale : {1., 1.5, 2.}) compositing(scale);
        widgetLayers();
        freshSurfacesAreTransparent();
        std::cout << "PASS compositing: layer-only refreshes, repaints under layers, overlap, moves and removal match a full render at 1x, 1.5x and 2x\n";
#if defined(__linux__)
        nativeWindow();
#endif
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
