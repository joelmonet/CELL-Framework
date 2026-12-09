// Original Cell Framework implementation; see LICENSE.
#pragma once
// Experimental GPU canvas (OpenGL 3.3 core).
//
// Geometry is Blend2D's: shapes, strokes and glyph outlines are built as
// BLPaths on the CPU, transformed to device space and flattened to line
// segments. Rasterization runs on the GPU by exact area coverage: every
// segment adds, to each pixel at or right of it on the rows it spans, the
// signed area of that pixel lying to its right. The sum is the pixel's
// covered area (winding-weighted), as in Blend2D's own analytic rasterizer.
// A resolve pass turns coverage into colour with the paint (solid, linear,
// radial or conic gradient, or image pattern), the clip and global alpha.
//
// Drawing happens into an offscreen RGBA8 target holding premultiplied
// colour, the same pixels a Blend2D Surface holds.
#include "draw_target.hpp"
#include "gpu_gl.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace cell::ui::detail {

class GpuRenderer {
public:
    struct Edge { float x0, y0, x1, y1; };
    struct Box { double x0, y0, x1, y1; };
    struct Paint {
        enum class Kind : int { solid = 0, linear = 1, radial = 2, conic = 3, pattern = 4 } kind = Kind::solid;
        std::array<float, 4> color{};    // premultiplied RGBA, 0-1
        std::array<float, 9> toPaint{};  // device -> paint space, column-major 3x3
        std::array<float, 6> values{};   // gradient geometry
        int extend{};                    // 0 pad, 1 repeat, 2 reflect
        const std::vector<std::uint8_t>* lut{};  // 256 premultiplied RGBA8 entries
        gl::Uint texture{};
        std::array<float, 4> area{};     // pattern source rectangle in texels
        bool nearest{};
    };
    struct Stats { std::uint64_t fills{}, edges{}, coveredPixels{}; };

    explicit GpuRenderer(const gl::Functions&);
    ~GpuRenderer();
    GpuRenderer(const GpuRenderer&) = delete;
    GpuRenderer& operator=(const GpuRenderer&) = delete;
    bool ready() const noexcept { return ready_; }
    const std::string& error() const noexcept { return error_; }
    const char* renderer() const noexcept { return rendererName_.c_str(); }

    bool resize(int width, int height);
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    // Whole target in premultiplied ARGB32, rows top-down.
    void upload(const void* pixels, std::intptr_t stride);
    void readBack(std::vector<std::uint32_t>& pixels);
    // The target framebuffer. Rows are stored bottom-up (OpenGL order).
    gl::Uint framebuffer() const noexcept { return targetFbo_; }

    void fill(const std::vector<Edge>&, const Box& bounds, const Box& clip, const Paint&, float alpha, BLCompOp, bool evenOdd);
    // Image textures, uploaded once per frame per image.
    gl::Uint texture(const BLImage&);
    void endFrame();
    const Stats& stats() const noexcept { return stats_; }
    void resetStats() noexcept { stats_ = {}; }
private:
    bool build();
    gl::Uint program(const char* vertex, const char* fragment);
    const gl::Functions gl_;  // a copy: the renderer may outlive its creator's table
    bool ready_{};
    std::string error_, rendererName_;
    int width_{}, height_{};
    gl::Uint vao_{}, edgeBuffer_{};
    gl::Uint targetTexture_{}, targetFbo_{}, accumTexture_{}, accumFbo_{}, lutTexture_{};
    gl::Uint accumProgram_{}, resolveProgram_{};
    struct Uniforms {
        gl::Int accumViewport{}, accumRight{};
        gl::Int viewport{}, rect{}, accum{}, evenOdd{}, clip{}, alpha{}, kind{}, color{}, toPaint{}, values{}, extend{}, lut{}, image{}, area{}, nearest{};
    } u_;
    std::unordered_map<const void*, gl::Uint> textures_;
    Stats stats_;
};

// A DrawTarget that rasterizes with a GpuRenderer.
class GpuTarget final : public DrawTarget {
public:
    explicit GpuTarget(GpuRenderer&);
    void save() override;
    void restore() override;
    void scale(double x, double y) override { state_.m.scale(x, y); }
    void translate(double x, double y) override { state_.m.translate(x, y); }
    void skew(double x, double y) override { state_.m.skew(x, y); }
    void rotate(double radians) override { state_.m.rotate(radians); }
    void apply_transform(const BLMatrix2D& m) override { state_.m.transform(m); }
    void set_global_alpha(double a) override { state_.alpha = a; }
    void clip_to_rect(const BLRect&) override;
    void set_comp_op(BLCompOp op) override { state_.op = op; }
    void set_stroke_width(double w) override { state_.stroke.width = w; }
    void set_stroke_caps(BLStrokeCap cap) override { state_.stroke.start_cap = state_.stroke.end_cap = uint8_t(cap); }
    void set_stroke_join(BLStrokeJoin join) override { state_.stroke.join = uint8_t(join); }
    void set_pattern_quality(BLPatternQuality q) override { state_.quality = q; }
    void fill_rect(const BLRect&, const Brush&) override;
    void fill_round_rect(const BLRoundRect&, const Brush&) override;
    void fill_circle(const BLCircle&, const Brush&) override;
    void fill_ellipse(const BLEllipse&, const Brush&) override;
    void fill_path(const BLPath&, const Brush&) override;
    void stroke_path(const BLPath&, const Brush&) override;
    void stroke_round_rect(const BLRoundRect&, const Brush&) override;
    void stroke_line(double x0, double y0, double x1, double y1, const Brush&) override;
    void stroke_ellipse(const BLEllipse&, const Brush&) override;
    void stroke_circle(const BLCircle&, const Brush&) override;
    void fill_utf8_text(const BLPoint&, const BLFont&, const char*, std::size_t, const Brush&) override;
    void blit_image(const BLRect&, const BLImage&) override;
    void blit_image(const BLRect&, const BLImage&, const BLRectI&) override;
    // Device-space clip for the whole session (partial repaints).
    void setDeviceClip(const GpuRenderer::Box& box) { state_.clip = box; }
private:
    struct State {
        BLMatrix2D m = BLMatrix2D::make_identity();
        double alpha = 1;
        BLCompOp op = BL_COMP_OP_SRC_OVER;
        BLStrokeOptions stroke;
        BLPatternQuality quality = BL_PATTERN_QUALITY_BILINEAR;
        GpuRenderer::Box clip{};
    };
    void fillDevice(const BLPath& userPath, const Brush&, bool evenOdd = false);
    void strokeUser(const BLPath& userPath, const Brush&);
    bool paintFor(const Brush&, GpuRenderer::Paint&);
    GpuRenderer& r_;
    State state_;
    std::vector<State> stack_;
    std::vector<GpuRenderer::Edge> edges_;
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> luts_;
};

} // namespace cell::ui::detail
