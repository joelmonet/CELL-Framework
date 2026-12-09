// Original Cell Framework implementation; see LICENSE.
#pragma once
// The drawing operations Canvas uses, behind one interface, so a Canvas can
// draw with Blend2D (BlendTarget) or on the GPU (GpuTarget, gpu_canvas.hpp).
// Method names and arguments follow BLContext, so canvas.cpp reads the same
// for both. Geometry types (paths, rectangles, fonts, gradients, patterns)
// stay Blend2D's: the GPU target builds and strokes shapes with Blend2D on
// the CPU and rasterizes the result on the GPU.
#include <blend2d/blend2d.h>
#include <cstddef>
#include <functional>

namespace cell::ui::detail {

// A fill or stroke style: solid colour, gradient or image pattern.
struct Brush {
    enum class Kind { solid, gradient, pattern } kind = Kind::solid;
    BLRgba32 color{};
    const BLGradient* gradient{};
    const BLPattern* pattern{};
    Brush(BLRgba32 c) : kind(Kind::solid), color(c) {}
    Brush(const BLGradient& g) : kind(Kind::gradient), gradient(&g) {}
    Brush(const BLPattern& p) : kind(Kind::pattern), pattern(&p) {}
};

class DrawTarget {
public:
    virtual ~DrawTarget() = default;
    virtual void save() = 0;
    virtual void restore() = 0;
    virtual void scale(double x, double y) = 0;
    virtual void translate(double x, double y) = 0;
    virtual void skew(double x, double y) = 0;
    virtual void rotate(double radians) = 0;
    virtual void apply_transform(const BLMatrix2D&) = 0;
    virtual void set_global_alpha(double) = 0;
    virtual void clip_to_rect(const BLRect&) = 0;
    virtual void set_comp_op(BLCompOp) = 0;
    virtual void set_stroke_width(double) = 0;
    virtual void set_stroke_caps(BLStrokeCap) = 0;
    virtual void set_stroke_join(BLStrokeJoin) = 0;
    virtual void set_pattern_quality(BLPatternQuality) = 0;
    virtual void fill_rect(const BLRect&, const Brush&) = 0;
    virtual void fill_round_rect(const BLRoundRect&, const Brush&) = 0;
    virtual void fill_circle(const BLCircle&, const Brush&) = 0;
    virtual void fill_ellipse(const BLEllipse&, const Brush&) = 0;
    virtual void fill_path(const BLPath&, const Brush&) = 0;
    virtual void stroke_path(const BLPath&, const Brush&) = 0;
    virtual void stroke_round_rect(const BLRoundRect&, const Brush&) = 0;
    virtual void stroke_line(double x0, double y0, double x1, double y1, const Brush&) = 0;
    virtual void stroke_ellipse(const BLEllipse&, const Brush&) = 0;
    virtual void stroke_circle(const BLCircle&, const Brush&) = 0;
    virtual void fill_utf8_text(const BLPoint&, const BLFont&, const char*, std::size_t, const Brush&) = 0;
    virtual void blit_image(const BLRect&, const BLImage&) = 0;
    virtual void blit_image(const BLRect&, const BLImage&, const BLRectI& area) = 0;
};

// Forwards to a BLContext.
class BlendTarget final : public DrawTarget {
public:
    explicit BlendTarget(BLContext& context) : c_(context) {}
    void save() override { c_.save(); }
    void restore() override { c_.restore(); }
    void scale(double x, double y) override { c_.scale(x, y); }
    void translate(double x, double y) override { c_.translate(x, y); }
    void skew(double x, double y) override { c_.skew(x, y); }
    void rotate(double radians) override { c_.rotate(radians); }
    void apply_transform(const BLMatrix2D& m) override { c_.apply_transform(m); }
    void set_global_alpha(double a) override { c_.set_global_alpha(a); }
    void clip_to_rect(const BLRect& r) override { c_.clip_to_rect(r); }
    void set_comp_op(BLCompOp op) override { c_.set_comp_op(op); }
    void set_stroke_width(double w) override { c_.set_stroke_width(w); }
    void set_stroke_caps(BLStrokeCap cap) override { c_.set_stroke_caps(cap); }
    void set_stroke_join(BLStrokeJoin join) override { c_.set_stroke_join(join); }
    void set_pattern_quality(BLPatternQuality q) override { c_.set_pattern_quality(q); }
    void fill_rect(const BLRect& r, const Brush& b) override { with(b, [&](const auto& s) { c_.fill_rect(r, s); }); }
    void fill_round_rect(const BLRoundRect& r, const Brush& b) override { with(b, [&](const auto& s) { c_.fill_round_rect(r, s); }); }
    void fill_circle(const BLCircle& r, const Brush& b) override { with(b, [&](const auto& s) { c_.fill_circle(r, s); }); }
    void fill_ellipse(const BLEllipse& r, const Brush& b) override { with(b, [&](const auto& s) { c_.fill_ellipse(r, s); }); }
    void fill_path(const BLPath& p, const Brush& b) override { with(b, [&](const auto& s) { c_.fill_path(p, s); }); }
    void stroke_path(const BLPath& p, const Brush& b) override { with(b, [&](const auto& s) { c_.stroke_path(p, s); }); }
    void stroke_round_rect(const BLRoundRect& r, const Brush& b) override { with(b, [&](const auto& s) { c_.stroke_round_rect(r, s); }); }
    void stroke_line(double x0, double y0, double x1, double y1, const Brush& b) override {
        with(b, [&](const auto& s) { c_.stroke_line(x0, y0, x1, y1, s); });
    }
    void stroke_ellipse(const BLEllipse& e, const Brush& b) override { with(b, [&](const auto& s) { c_.stroke_ellipse(e, s); }); }
    void stroke_circle(const BLCircle& e, const Brush& b) override { with(b, [&](const auto& s) { c_.stroke_circle(e, s); }); }
    void fill_utf8_text(const BLPoint& at, const BLFont& font, const char* text, std::size_t size, const Brush& b) override {
        with(b, [&](const auto& s) { c_.fill_utf8_text(at, font, text, size, s); });
    }
    void blit_image(const BLRect& r, const BLImage& image) override { c_.blit_image(r, image); }
    void blit_image(const BLRect& r, const BLImage& image, const BLRectI& area) override { c_.blit_image(r, image, area); }
private:
    template <class F> static void with(const Brush& b, F&& f) {
        switch (b.kind) {
        case Brush::Kind::solid: f(b.color); break;
        case Brush::Kind::gradient: f(*b.gradient); break;
        case Brush::Kind::pattern: f(*b.pattern); break;
        }
    }
    BLContext& c_;
};

} // namespace cell::ui::detail

namespace cell::ui { class Canvas; }
namespace cell::ui::detail {
// Paints with a Canvas over `target`, with the bundled fonts a Surface uses.
void paintTarget(DrawTarget& target, const std::function<void(Canvas&)>& paint);
} // namespace cell::ui::detail
