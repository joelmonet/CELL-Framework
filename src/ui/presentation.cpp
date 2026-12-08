// Original Cell Framework implementation; see LICENSE.
#include "presentation.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace cell::ui::detail {

PixelRect unite(const PixelRect& a, const PixelRect& b) noexcept {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
}

PixelRect intersect(const PixelRect& a, const PixelRect& b) noexcept {
    const int x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    const int right = std::min(a.right(), b.right()), bottom = std::min(a.bottom(), b.bottom());
    if (right <= x || bottom <= y) return {};
    return {x, y, right - x, bottom - y};
}

PixelRect devicePixels(Rect logical, double scale, int width, int height) noexcept {
    if (!(scale > 0) || width <= 0 || height <= 0) return {};
    if (!std::isfinite(logical.x) || !std::isfinite(logical.y) || !std::isfinite(logical.width) || !std::isfinite(logical.height)) return {0, 0, width, height};
    if (logical.width <= 0 || logical.height <= 0) return {};
    const auto clampEdge = [](double value, int limit) {
        if (value <= 0) return 0;
        if (value >= limit) return limit;
        return int(value);
    };
    const int left = clampEdge(std::floor(logical.x * scale) - 1, width);
    const int top = clampEdge(std::floor(logical.y * scale) - 1, height);
    const int right = clampEdge(std::ceil((logical.x + logical.width) * scale) + 1, width);
    const int bottom = clampEdge(std::ceil((logical.y + logical.height) * scale) + 1, height);
    if (right <= left || bottom <= top) return {};
    return {left, top, right - left, bottom - top};
}

void DirtyRegion::setBounds(int width, int height) noexcept {
    width_ = std::max(0, width);
    height_ = std::max(0, height);
    // Rectangles from the previous size no longer describe this surface.
    count_ = 0;
}

void DirtyRegion::add(PixelRect rect) noexcept {
    rect = intersect(rect, {0, 0, width_, height_});
    if (rect.empty()) return;
    for (std::size_t i = 0; i < count_; ++i)
        if (rects_[i].contains(rect) || rects_[i] == rect) return;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count_; ++i)
        if (!rect.contains(rects_[i])) rects_[kept++] = rects_[i];
    count_ = kept;
    if (count_ < capacity) {
        rects_[count_++] = rect;
        return;
    }
    // Full: merge the pair (including the new rectangle) whose union adds the
    // least area not already covered by the pair, then drop anything the
    // merged rectangle now contains.
    std::array<PixelRect, capacity + 1> all{};
    std::copy_n(rects_.begin(), count_, all.begin());
    all[count_] = rect;
    const std::size_t total = count_ + 1;
    std::size_t bestA = 0, bestB = 1;
    std::uint64_t bestGrowth = std::numeric_limits<std::uint64_t>::max();
    for (std::size_t i = 0; i < total; ++i)
        for (std::size_t j = i + 1; j < total; ++j) {
            const auto merged = unite(all[i], all[j]).area();
            const auto covered = all[i].area() + all[j].area();
            const auto growth = merged > covered ? merged - covered : 0;
            if (growth < bestGrowth) { bestGrowth = growth; bestA = i; bestB = j; }
        }
    const auto merged = unite(all[bestA], all[bestB]);
    count_ = 0;
    for (std::size_t i = 0; i < total; ++i)
        if (i != bestA && i != bestB && !merged.contains(all[i])) rects_[count_++] = all[i];
    rects_[count_++] = merged;
}

PixelRect DirtyRegion::bounds() const noexcept {
    PixelRect result{};
    for (std::size_t i = 0; i < count_; ++i) result = unite(result, rects_[i]);
    return result;
}

std::uint64_t DirtyRegion::area() const noexcept {
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < count_; ++i) total += rects_[i].area();
    return total;
}

std::span<const PixelRect> DirtyRegion::paintPlan(std::array<PixelRect, capacity>& storage) const noexcept {
    if (count_ == 0) return {};
    const auto box = bounds();
    // Rectangles can overlap slightly after merging; their summed area is an
    // upper bound of the pixels a per-rectangle repaint touches.
    if (count_ == 1 || count_ > 4 || area() * 10 >= box.area() * 6) {
        storage[0] = box;
        return {storage.data(), 1};
    }
    std::copy_n(rects_.begin(), count_, storage.begin());
    return {storage.data(), count_};
}

void paintRegions(Surface& surface, Editor& editor, double scale, std::span<const PixelRect> rects) {
    if (rects.empty()) return;
    const Rect bounds{0, 0, surface.width() / scale, surface.height() / scale};
    const bool full = rects.size() == 1 && rects[0] == PixelRect{0, 0, surface.width(), surface.height()};
    surface.render([&](Canvas& canvas) {
        if (full) {
            canvas.scale(scale, scale);
            editor.paint(canvas, bounds);
            return;
        }
        for (const auto& rect : rects) {
            canvas.save();
            canvas.clip({double(rect.x), double(rect.y), double(rect.width), double(rect.height)});
            canvas.scale(scale, scale);
            editor.paint(canvas, bounds);
            canvas.restore();
        }
    });
}

WindowPresentation resolvePresentation(WindowPresentation requested) noexcept {
    const char* value = std::getenv("CELL_UI_PRESENTER");
    if (!value) return requested;
    if (!std::strcmp(value, "software") || !std::strcmp(value, "cpu")) return WindowPresentation::software;
    if (!std::strcmp(value, "gpu")) return WindowPresentation::gpu;
    if (!std::strcmp(value, "automatic") || !std::strcmp(value, "auto")) return WindowPresentation::automatic;
    return requested;
}

void recordFrame(WindowPresentationStats& stats, bool partial, double paint, double present, std::span<const PixelRect> dirty) noexcept {
    ++stats.frames;
    if (partial) ++stats.partialFrames;
    stats.lastPaintMilliseconds = paint;
    stats.lastPresentMilliseconds = present;
    stats.worstPaintMilliseconds = std::max(stats.worstPaintMilliseconds, paint);
    stats.worstPresentMilliseconds = std::max(stats.worstPresentMilliseconds, present);
    std::uint64_t pixels = 0;
    for (const auto& rect : dirty) pixels += rect.area();
    stats.lastPresentedPixels = pixels;
}

} // namespace cell::ui::detail
