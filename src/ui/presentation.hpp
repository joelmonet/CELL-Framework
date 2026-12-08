// Original Cell Framework implementation; see LICENSE.
#pragma once
// Platform-neutral pieces of native window presentation: dirty-region
// bookkeeping, clipped repainting and the backend interface implemented by
// the GPU (OpenGL/GLX, Direct3D 11, Metal) and software (X11 image, GDI,
// CoreGraphics) presenters. Every function here runs on the GUI thread.
#include <cell/ui.hpp>
#include <array>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace cell::ui::detail {

struct PixelRect {
    int x{}, y{}, width{}, height{};
    bool empty() const noexcept { return width <= 0 || height <= 0; }
    int right() const noexcept { return x + width; }
    int bottom() const noexcept { return y + height; }
    std::uint64_t area() const noexcept { return empty() ? 0 : std::uint64_t(width) * std::uint64_t(height); }
    bool contains(const PixelRect& other) const noexcept {
        return !empty() && !other.empty() && other.x >= x && other.y >= y && other.right() <= right() && other.bottom() <= bottom();
    }
    bool operator==(const PixelRect&) const = default;
};
PixelRect unite(const PixelRect& a, const PixelRect& b) noexcept;
PixelRect intersect(const PixelRect& a, const PixelRect& b) noexcept;

// Converts a logical editor rectangle to device pixels at the given content
// scale. The result is expanded by one pixel on each side so antialiased
// edges, hairlines and rounding at fractional scales are always repainted.
PixelRect devicePixels(Rect logical, double scale, int width, int height) noexcept;

// A small bounded set of dirty rectangles. Adding a rectangle drops any
// rectangle it covers; when the set is full the pair whose union grows the
// least is merged, so memory and repaint calls stay bounded however many
// invalidations an editor issues between frames.
class DirtyRegion {
public:
    static constexpr std::size_t capacity = 8;
    void setBounds(int width, int height) noexcept;
    void add(PixelRect) noexcept;
    void addAll() noexcept { add({0, 0, width_, height_}); }
    void clear() noexcept { count_ = 0; }
    bool empty() const noexcept { return count_ == 0; }
    std::span<const PixelRect> rects() const noexcept { return {rects_.data(), count_}; }
    PixelRect bounds() const noexcept;
    std::uint64_t area() const noexcept;
    // Rectangles worth repainting individually. Few, sparse rectangles are
    // painted one by one; otherwise a single bounding rectangle is cheaper
    // than walking the editor's scene several times.
    std::span<const PixelRect> paintPlan(std::array<PixelRect, capacity>& storage) const noexcept;
private:
    std::array<PixelRect, capacity> rects_{};
    std::size_t count_{};
    int width_{}, height_{};
};

// Repaints only the given device-pixel rectangles. The editor still receives
// its complete logical bounds, so layout is identical to a full repaint; the
// canvas is clipped to each rectangle in device space before scaling.
void paintRegions(Surface&, Editor&, double contentScale, std::span<const PixelRect>);

// Keeps what Editor::paint drew under each layer, so a layer can redraw
// over its background without the editor painting again.
//
// Each frame: layers touched by the repainted rectangles, layers the editor
// refreshed, and any layer overlapping one of those are redrawn. Their saved
// backgrounds are written back first (top layer first), the rectangles are
// painted, backgrounds under touched layers are saved again, and the layers
// are drawn in order. A changed layer list, layer bounds, scale or size
// repaints the whole editor once.
class LayerCompositor {
public:
    struct Result { bool painted{}; std::size_t layersDrawn{}; };
    // `rects` may be empty when only layers changed. Every device rectangle
    // that changed is added to `presented`.
    Result paint(Surface&, Editor&, double scale, std::span<const PixelRect> rects, DirtyRegion& presented);
    void reset() noexcept { layers_.clear(); width_ = height_ = 0; }
    std::size_t layerCount() const noexcept { return layers_.size(); }
private:
    struct Saved {
        std::uint32_t id{};
        Rect logical;
        PixelRect device;
        std::vector<std::uint32_t> background;
        bool valid{};
    };
    void save(Surface&, Saved&);
    void restore(Surface&, const Saved&);
    std::vector<Saved> layers_;
    double scale_{};
    int width_{}, height_{};
};

// The layer's device rectangle: every pixel it can touch at `scale`.
PixelRect layerPixels(Rect logical, double scale, int width, int height) noexcept;

// Frame rate: the display refresh limited by the window's setting. A rate
// outside 15-240 Hz (or an unknown one) is treated as 60 Hz.
struct FramePacing {
    double limit = 60;
    double refresh = 0;
    std::chrono::steady_clock::time_point next{};
    double rate() const noexcept {
        double r = refresh >= 15 && refresh <= 480 ? refresh : 60;
        if (limit > 0) r = std::min(r, limit);
        return std::clamp(r, 15., 240.);
    }
    int intervalMilliseconds() const noexcept { return std::max(1, int(1000. / rate() + .5)); }
    // True when a frame is due. Frames are scheduled one interval apart, so
    // a host that polls often gets exactly the target rate. A call up to a
    // quarter interval early still counts (timers round and hosts jitter),
    // and a host slower than the target gets a frame on every call.
    bool due(std::chrono::steady_clock::time_point now) noexcept {
        const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1. / rate()));
        if (next.time_since_epoch().count() == 0 || now >= next + interval) { next = now + interval; return true; }
        if (now + interval / 4 < next) return false;
        next += interval;
        return true;
    }
    void record(WindowPresentationStats& stats) const noexcept { stats.displayRefreshRate = refresh; stats.targetFrameRate = rate(); }
};

#if defined(__linux__) && !defined(__ANDROID__)
// The refresh rate of the monitor that holds most of `window` (XRandR 1.2,
// loaded at runtime), or 0 when it cannot be found.
double x11RefreshRate(void* display, unsigned long window);
#endif

struct FrameView {
    const void* pixels{};
    std::intptr_t stride{};
    int width{}, height{};
};

class Presenter {
public:
    virtual ~Presenter() = default;
    virtual const char* name() const noexcept = 0;
    virtual bool gpu() const noexcept = 0;
    // Allocates backing resources for a new surface size. A presenter must
    // receive a full-frame present after a successful resize.
    virtual bool resize(int width, int height) = 0;
    // Copies the dirty rectangles of the frame to the screen. Returns false
    // when the backend has failed; the window then falls back to software.
    virtual bool present(const FrameView&, std::span<const PixelRect> dirty) = 0;
    // Test hook: draws the current contents once more and reads the result
    // back in top-down premultiplied ARGB32. Backends that cannot read back
    // return false.
    virtual bool readBack(std::vector<std::uint32_t>&, int& width, int& height) { (void)width; (void)height; return false; }
};

// Resolves the requested backend with the CELL_UI_PRESENTER environment
// override ("software" or "gpu"). The variable lets a user or support
// engineer bypass a GPU driver problem without rebuilding the product.
WindowPresentation resolvePresentation(WindowPresentation requested) noexcept;

// Shared frame bookkeeping for the native windows.
struct FrameClock {
    using clock = std::chrono::steady_clock;
    clock::time_point started = clock::now();
    double elapsedMilliseconds() const noexcept {
        return std::chrono::duration<double, std::milli>(clock::now() - started).count();
    }
};
void recordFrame(WindowPresentationStats&, bool partial, double paintMilliseconds, double presentMilliseconds, std::span<const PixelRect> dirty) noexcept;

} // namespace cell::ui::detail
