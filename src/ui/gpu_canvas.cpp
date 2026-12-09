// Original Cell Framework implementation; see LICENSE.
#include "gpu_canvas.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace cell::ui::detail {
namespace {

// Pass 1: each instance is one line segment in device pixels (y down). Its
// quad spans the rows the segment touches, from the segment's left edge to
// the right edge of the path's bounding box.
constexpr const char* accumVertex = R"(#version 330 core
layout(location = 0) in vec4 edge;
uniform vec2 viewport;
uniform float right;
out vec4 vEdge;
out vec2 vPos;
void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    float x0 = floor(min(edge.x, edge.z));
    float y0 = floor(min(edge.y, edge.w));
    float y1 = ceil(max(edge.y, edge.w));
    vec2 p = vec2(mix(x0, right, corner.x), mix(y0, y1, corner.y));
    vEdge = edge;
    vPos = p;
    gl_Position = vec4(p.x / viewport.x * 2.0 - 1.0, 1.0 - p.y / viewport.y * 2.0, 0.0, 1.0);
}
)";

// The signed area of pixel [px, px+1] x [py, py+1] lying right of the
// segment, within the rows the segment spans. H is the antiderivative of
// clamp(u, 0, 1), so the average coverage across the segment's height is
// a closed form.
constexpr const char* accumFragment = R"(#version 330 core
in vec4 vEdge;
in vec2 vPos;
layout(location = 0) out float coverage;
float H(float u) { return u <= 0.0 ? 0.0 : (u < 1.0 ? 0.5 * u * u : u - 0.5); }
void main() {
    vec2 px = floor(vPos);
    float top = min(vEdge.y, vEdge.w), bottom = max(vEdge.y, vEdge.w);
    float ya = max(top, px.y), yb = min(bottom, px.y + 1.0);
    if (yb <= ya) discard;
    float direction = vEdge.w > vEdge.y ? 1.0 : -1.0;
    float slope = (vEdge.z - vEdge.x) / (vEdge.w - vEdge.y);
    float xa = vEdge.x + (ya - vEdge.y) * slope;
    float xb = vEdge.x + (yb - vEdge.y) * slope;
    float ua = px.x + 1.0 - xa, ub = px.x + 1.0 - xb;
    float average;
    if (min(ua, ub) >= 1.0) average = 1.0;
    else if (max(ua, ub) <= 0.0) average = 0.0;
    else if (abs(ub - ua) < 1e-5) average = clamp(0.5 * (ua + ub), 0.0, 1.0);
    else average = (H(ub) - H(ua)) / (ub - ua);
    coverage = direction * (yb - ya) * average;
}
)";

// Pass 2: one quad over the bounding box.
constexpr const char* resolveVertex = R"(#version 330 core
uniform vec2 viewport;
uniform vec4 rect;
out vec2 vPos;
void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec2 p = mix(rect.xy, rect.zw, corner);
    vPos = p;
    gl_Position = vec4(p.x / viewport.x * 2.0 - 1.0, 1.0 - p.y / viewport.y * 2.0, 0.0, 1.0);
}
)";

constexpr const char* resolveFragment = R"(#version 330 core
in vec2 vPos;
out vec4 colour;
uniform sampler2D accum;
uniform int evenOdd;
uniform vec4 clip;
uniform float alpha;
uniform int kind;
uniform vec4 color;
uniform mat3 toPaint;
uniform float values[6];
uniform int extend;
uniform sampler2D lut;
uniform sampler2D image;
uniform vec4 area;
uniform int nearest;
const float pi = 3.14159265358979323846;

float extendT(float t) {
    if (extend == 1) return fract(t);
    if (extend == 2) { float m = mod(t, 2.0); return m > 1.0 ? 2.0 - m : m; }
    return clamp(t, 0.0, 1.0);
}
int wrap(int v, int size) {
    if (extend == 1) { int m = v % size; return m < 0 ? m + size : m; }
    if (extend == 2) { int period = 2 * size; int m = v % period; if (m < 0) m += period; return m >= size ? period - 1 - m : m; }
    return clamp(v, 0, size - 1);
}
vec4 texel(ivec2 p) {
    ivec2 size = ivec2(area.zw);
    return texelFetch(image, ivec2(area.xy) + ivec2(wrap(p.x, size.x), wrap(p.y, size.y)), 0);
}
vec4 gradientAt(float t) {
    return texelFetch(lut, ivec2(int(clamp(floor(extendT(t) * 255.0 + 0.5), 0.0, 255.0)), 0), 0);
}
vec4 paint(vec2 device) {
    if (kind == 0) return color;
    vec2 p = (toPaint * vec3(device, 1.0)).xy;
    if (kind == 1) {
        vec2 a = vec2(values[0], values[1]), d = vec2(values[2], values[3]) - a;
        float len = dot(d, d);
        return gradientAt(len > 0.0 ? dot(p - a, d) / len : 0.0);
    }
    if (kind == 2) {
        // Two-point radial: circle centre c, focal point f, radius r.
        vec2 c = vec2(values[0], values[1]), f = vec2(values[2], values[3]);
        float r = values[4];
        vec2 d = c - f, q = p - f;
        float A = dot(d, d) - r * r, B = dot(q, d), C = dot(q, q);
        float t;
        if (abs(A) < 1e-9) t = B != 0.0 ? C / (2.0 * B) : 0.0;
        else { float disc = B * B - A * C; t = disc < 0.0 ? 0.0 : (B - sqrt(disc)) / A; }
        return gradientAt(t);
    }
    if (kind == 3) {
        float angle = atan(p.y - values[1], p.x - values[0]) - values[2];
        return gradientAt(fract(angle / (2.0 * pi)) * max(values[3], 1.0));
    }
    // Image pattern.
    if (nearest == 1) return texel(ivec2(floor(p)));
    vec2 q = p - 0.5;
    vec2 i = floor(q), f = q - i;
    ivec2 b = ivec2(i);
    return mix(mix(texel(b), texel(b + ivec2(1, 0)), f.x), mix(texel(b + ivec2(0, 1)), texel(b + ivec2(1, 1)), f.x), f.y);
}
void main() {
    float a = texelFetch(accum, ivec2(gl_FragCoord.xy), 0).r;
    float cover = evenOdd == 1 ? 1.0 - abs(1.0 - mod(abs(a), 2.0)) : min(abs(a), 1.0);
    vec2 px = floor(vPos);
    vec2 lo = max(px, clip.xy), hi = min(px + 1.0, clip.zw);
    cover *= max(hi.x - lo.x, 0.0) * max(hi.y - lo.y, 0.0);
    if (cover <= 0.0) discard;
    colour = paint(vPos) * (cover * alpha);
}
)";

} // namespace

GpuRenderer::GpuRenderer(const gl::Functions& functions) : gl_(functions) { ready_ = build(); }

GpuRenderer::~GpuRenderer() {
    for (const auto& [key, texture] : textures_) gl_.DeleteTextures(1, &texture);
    const gl::Uint textures[]{targetTexture_, accumTexture_, lutTexture_};
    gl_.DeleteTextures(3, textures);
    const gl::Uint framebuffers[]{targetFbo_, accumFbo_};
    gl_.DeleteFramebuffers(2, framebuffers);
    if (edgeBuffer_) gl_.DeleteBuffers(1, &edgeBuffer_);
    if (vao_) gl_.DeleteVertexArrays(1, &vao_);
    if (accumProgram_) gl_.DeleteProgram(accumProgram_);
    if (resolveProgram_) gl_.DeleteProgram(resolveProgram_);
}

gl::Uint GpuRenderer::program(const char* vertex, const char* fragment) {
    const auto compile = [&](gl::Enum type, const char* source) -> gl::Uint {
        const auto shader = gl_.CreateShader(type);
        gl_.ShaderSource(shader, 1, &source, nullptr);
        gl_.CompileShader(shader);
        gl::Int ok = 0;
        gl_.GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048]{};
            gl_.GetShaderInfoLog(shader, sizeof log, nullptr, log);
            error_ = std::string("shader compile failed: ") + log;
            gl_.DeleteShader(shader);
            return 0;
        }
        return shader;
    };
    const auto vs = compile(gl::VERTEX_SHADER, vertex), fs = compile(gl::FRAGMENT_SHADER, fragment);
    if (!vs || !fs) return 0;
    const auto p = gl_.CreateProgram();
    gl_.AttachShader(p, vs);
    gl_.AttachShader(p, fs);
    gl_.LinkProgram(p);
    gl_.DeleteShader(vs);
    gl_.DeleteShader(fs);
    gl::Int ok = 0;
    gl_.GetProgramiv(p, gl::LINK_STATUS, &ok);
    if (!ok) {
        char log[2048]{};
        gl_.GetProgramInfoLog(p, sizeof log, nullptr, log);
        error_ = std::string("program link failed: ") + log;
        gl_.DeleteProgram(p);
        return 0;
    }
    return p;
}

bool GpuRenderer::build() {
    if (const auto* name = gl_.GetString(gl::RENDERER)) rendererName_ = reinterpret_cast<const char*>(name);
    accumProgram_ = program(accumVertex, accumFragment);
    resolveProgram_ = program(resolveVertex, resolveFragment);
    if (!accumProgram_ || !resolveProgram_) return false;
    const auto at = [&](gl::Uint p, const char* name) { return gl_.GetUniformLocation(p, name); };
    u_.accumViewport = at(accumProgram_, "viewport");
    u_.accumRight = at(accumProgram_, "right");
    u_.viewport = at(resolveProgram_, "viewport");
    u_.rect = at(resolveProgram_, "rect");
    u_.accum = at(resolveProgram_, "accum");
    u_.evenOdd = at(resolveProgram_, "evenOdd");
    u_.clip = at(resolveProgram_, "clip");
    u_.alpha = at(resolveProgram_, "alpha");
    u_.kind = at(resolveProgram_, "kind");
    u_.color = at(resolveProgram_, "color");
    u_.toPaint = at(resolveProgram_, "toPaint");
    u_.values = at(resolveProgram_, "values");
    u_.extend = at(resolveProgram_, "extend");
    u_.lut = at(resolveProgram_, "lut");
    u_.image = at(resolveProgram_, "image");
    u_.area = at(resolveProgram_, "area");
    u_.nearest = at(resolveProgram_, "nearest");
    gl_.GenVertexArrays(1, &vao_);
    gl_.BindVertexArray(vao_);
    gl_.GenBuffers(1, &edgeBuffer_);
    gl_.BindBuffer(gl::ARRAY_BUFFER, edgeBuffer_);
    gl_.VertexAttribPointer(0, 4, gl::FLOAT, 0, sizeof(Edge), nullptr);
    gl_.EnableVertexAttribArray(0);
    gl_.VertexAttribDivisor(0, 1);
    gl_.GenTextures(1, &lutTexture_);
    gl_.BindTexture(gl::TEXTURE_2D, lutTexture_);
    gl_.TexImage2D(gl::TEXTURE_2D, 0, int(gl::RGBA8), 256, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
    gl_.TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, int(gl::NEAREST));
    gl_.TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, int(gl::NEAREST));
    if (gl_.GetError() != gl::NO_ERROR) { error_ = "OpenGL setup failed"; return false; }
    return true;
}

bool GpuRenderer::resize(int width, int height) {
    if (!ready_ || width < 1 || height < 1 || width > 16384 || height > 16384) return false;
    if (width == width_ && height == height_) return true;
    const auto make = [&](gl::Uint& texture, gl::Uint& fbo, gl::Enum internal, gl::Enum format, gl::Enum type) {
        if (!texture) gl_.GenTextures(1, &texture);
        gl_.BindTexture(gl::TEXTURE_2D, texture);
        gl_.TexImage2D(gl::TEXTURE_2D, 0, int(internal), width, height, 0, format, type, nullptr);
        gl_.TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, int(gl::NEAREST));
        gl_.TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, int(gl::NEAREST));
        if (!fbo) gl_.GenFramebuffers(1, &fbo);
        gl_.BindFramebuffer(gl::FRAMEBUFFER, fbo);
        gl_.FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, texture, 0);
        return gl_.CheckFramebufferStatus(gl::FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
    };
    if (!make(targetTexture_, targetFbo_, gl::RGBA8, gl::RGBA, gl::UNSIGNED_BYTE) || !make(accumTexture_, accumFbo_, gl::R32F, gl::RED, gl::FLOAT)) {
        error_ = "the render targets could not be created";
        return false;
    }
    width_ = width;
    height_ = height;
    gl_.BindFramebuffer(gl::FRAMEBUFFER, targetFbo_);
    gl_.Disable(gl::SCISSOR_TEST);
    gl_.ClearColor(0, 0, 0, 0);
    gl_.Clear(gl::COLOR_BUFFER_BIT);
    return true;
}

void GpuRenderer::upload(const void* pixels, std::intptr_t stride) {
    // Device rows are top-down; the target stores them bottom-up.
    std::vector<std::uint32_t> flipped(std::size_t(width_) * std::size_t(height_));
    for (int y = 0; y < height_; ++y)
        std::memcpy(flipped.data() + std::size_t(height_ - 1 - y) * std::size_t(width_),
                    static_cast<const std::byte*>(pixels) + y * stride, std::size_t(width_) * 4);
    gl_.BindTexture(gl::TEXTURE_2D, targetTexture_);
    gl_.PixelStorei(gl::UNPACK_ALIGNMENT, 4);
    gl_.TexSubImage2D(gl::TEXTURE_2D, 0, 0, 0, width_, height_, gl::BGRA, gl::UNSIGNED_BYTE, flipped.data());
}

void GpuRenderer::readBack(std::vector<std::uint32_t>& pixels) {
    std::vector<std::uint32_t> raw(std::size_t(width_) * std::size_t(height_));
    gl_.BindFramebuffer(gl::FRAMEBUFFER, targetFbo_);
    gl_.PixelStorei(gl::PACK_ALIGNMENT, 4);
    gl_.ReadPixels(0, 0, width_, height_, gl::BGRA, gl::UNSIGNED_BYTE, raw.data());
    pixels.resize(raw.size());
    for (int y = 0; y < height_; ++y)
        std::memcpy(pixels.data() + std::size_t(y) * std::size_t(width_), raw.data() + std::size_t(height_ - 1 - y) * std::size_t(width_),
                    std::size_t(width_) * 4);
}

gl::Uint GpuRenderer::texture(const BLImage& image) {
    BLImageData data{};
    if (image.get_data(&data) != BL_SUCCESS || !data.pixel_data || data.size.w < 1 || data.size.h < 1) return 0;
    const void* key = data.pixel_data;
    if (const auto found = textures_.find(key); found != textures_.end()) return found->second;
    gl::Uint texture{};
    gl_.GenTextures(1, &texture);
    gl_.BindTexture(gl::TEXTURE_2D, texture);
    gl_.PixelStorei(gl::UNPACK_ALIGNMENT, 4);
    gl_.PixelStorei(gl::UNPACK_ROW_LENGTH, int(data.stride / 4));
    // PRGB32 and XRGB32 share memory order; XRGB alpha is forced opaque below.
    std::vector<std::uint32_t> opaque;
    const void* pixels = data.pixel_data;
    if (data.format == BL_FORMAT_XRGB32) {
        opaque.resize(std::size_t(data.size.w) * std::size_t(data.size.h));
        for (int y = 0; y < data.size.h; ++y)
            for (int x = 0; x < data.size.w; ++x)
                opaque[std::size_t(y) * std::size_t(data.size.w) + std::size_t(x)] =
                    reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(data.pixel_data) + y * data.stride)[x] | 0xff000000u;
        gl_.PixelStorei(gl::UNPACK_ROW_LENGTH, 0);
        pixels = opaque.data();
    }
    gl_.TexImage2D(gl::TEXTURE_2D, 0, int(gl::RGBA8), data.size.w, data.size.h, 0, gl::BGRA, gl::UNSIGNED_BYTE, pixels);
    gl_.PixelStorei(gl::UNPACK_ROW_LENGTH, 0);
    gl_.TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, int(gl::NEAREST));
    gl_.TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, int(gl::NEAREST));
    textures_[key] = texture;
    return texture;
}

void GpuRenderer::endFrame() {
    for (const auto& [key, texture] : textures_) gl_.DeleteTextures(1, &texture);
    textures_.clear();
    gl_.Flush();
}

void GpuRenderer::fill(const std::vector<Edge>& edges, const Box& bounds, const Box& clip, const Paint& paint, float alpha, BLCompOp op,
                       bool evenOdd) {
    if (edges.empty() || !(alpha > 0)) return;
    const int x0 = std::max(0, int(std::floor(std::max(bounds.x0, clip.x0))));
    const int y0 = std::max(0, int(std::floor(std::max(bounds.y0, clip.y0))));
    const int x1 = std::min(width_, int(std::ceil(std::min(bounds.x1, clip.x1))));
    const int y1 = std::min(height_, int(std::ceil(std::min(bounds.y1, clip.y1))));
    if (x1 <= x0 || y1 <= y0) return;
    ++stats_.fills;
    stats_.edges += edges.size();
    stats_.coveredPixels += std::uint64_t(x1 - x0) * std::uint64_t(y1 - y0);

    gl_.Viewport(0, 0, width_, height_);
    gl_.Enable(gl::SCISSOR_TEST);
    gl_.Scissor(x0, height_ - y1, x1 - x0, y1 - y0);

    // Pass 1: coverage.
    gl_.BindFramebuffer(gl::FRAMEBUFFER, accumFbo_);
    gl_.Disable(gl::BLEND);
    gl_.ClearColor(0, 0, 0, 0);
    gl_.Clear(gl::COLOR_BUFFER_BIT);
    gl_.Enable(gl::BLEND);
    gl_.BlendEquation(gl::FUNC_ADD);
    gl_.BlendFuncSeparate(gl::ONE, gl::ONE, gl::ONE, gl::ONE);
    gl_.UseProgram(accumProgram_);
    gl_.Uniform2f(u_.accumViewport, float(width_), float(height_));
    gl_.Uniform1f(u_.accumRight, float(x1));
    gl_.BindVertexArray(vao_);
    gl_.BindBuffer(gl::ARRAY_BUFFER, edgeBuffer_);
    gl_.BufferData(gl::ARRAY_BUFFER, gl::Sizeiptr(edges.size() * sizeof(Edge)), edges.data(), gl::STREAM_DRAW);
    gl_.DrawArraysInstanced(gl::TRIANGLE_STRIP, 0, 4, gl::Sizei(edges.size()));

    // Pass 2: paint.
    gl_.BindFramebuffer(gl::FRAMEBUFFER, targetFbo_);
    switch (op) {
    case BL_COMP_OP_MULTIPLY:  // exact over an opaque destination
        gl_.BlendFuncSeparate(gl::DST_COLOR, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA); break;
    case BL_COMP_OP_SCREEN:
        gl_.BlendFuncSeparate(gl::ONE, gl::ONE_MINUS_SRC_COLOR, gl::ONE, gl::ONE_MINUS_SRC_ALPHA); break;
    case BL_COMP_OP_SRC_COPY:
        gl_.BlendFuncSeparate(gl::ONE, gl::ZERO, gl::ONE, gl::ZERO); break;
    default:
        gl_.BlendFuncSeparate(gl::ONE, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA); break;
    }
    gl_.UseProgram(resolveProgram_);
    gl_.Uniform2f(u_.viewport, float(width_), float(height_));
    gl_.Uniform4f(u_.rect, float(x0), float(y0), float(x1), float(y1));
    gl_.ActiveTexture(gl::TEXTURE0);
    gl_.BindTexture(gl::TEXTURE_2D, accumTexture_);
    gl_.Uniform1i(u_.accum, 0);
    gl_.Uniform1i(u_.evenOdd, evenOdd ? 1 : 0);
    gl_.Uniform4f(u_.clip, float(clip.x0), float(clip.y0), float(clip.x1), float(clip.y1));
    gl_.Uniform1f(u_.alpha, alpha);
    gl_.Uniform1i(u_.kind, int(paint.kind));
    gl_.Uniform4f(u_.color, paint.color[0], paint.color[1], paint.color[2], paint.color[3]);
    gl_.UniformMatrix3fv(u_.toPaint, 1, 0, paint.toPaint.data());
    for (int i = 0; i < 6; ++i) {
        const std::string name = "values[" + std::to_string(i) + "]";
        gl_.Uniform1f(gl_.GetUniformLocation(resolveProgram_, name.c_str()), paint.values[std::size_t(i)]);
    }
    gl_.Uniform1i(u_.extend, paint.extend);
    gl_.ActiveTexture(gl::TEXTURE1);
    gl_.BindTexture(gl::TEXTURE_2D, lutTexture_);
    if (paint.lut) gl_.TexSubImage2D(gl::TEXTURE_2D, 0, 0, 0, 256, 1, gl::RGBA, gl::UNSIGNED_BYTE, paint.lut->data());
    gl_.Uniform1i(u_.lut, 1);
    gl_.ActiveTexture(gl::TEXTURE2);
    gl_.BindTexture(gl::TEXTURE_2D, paint.texture ? paint.texture : lutTexture_);
    gl_.Uniform1i(u_.image, 2);
    gl_.Uniform4f(u_.area, paint.area[0], paint.area[1], std::max(1.f, paint.area[2]), std::max(1.f, paint.area[3]));
    gl_.Uniform1i(u_.nearest, paint.nearest ? 1 : 0);
    gl_.DrawArrays(gl::TRIANGLE_STRIP, 0, 4);
    gl_.ActiveTexture(gl::TEXTURE0);
    gl_.Disable(gl::SCISSOR_TEST);
}

// ---------------------------------------------------------------------------

namespace {
constexpr double tolerance = 0.1;  // device pixels between curve and chords

struct Flattener {
    std::vector<GpuRenderer::Edge>& out;
    GpuRenderer::Box box{1e300, 1e300, -1e300, -1e300};
    BLPoint start{}, current{};
    bool open{};
    void extend(BLPoint p) {
        box.x0 = std::min(box.x0, p.x); box.y0 = std::min(box.y0, p.y);
        box.x1 = std::max(box.x1, p.x); box.y1 = std::max(box.y1, p.y);
    }
    void line(BLPoint to) {
        if (current.y != to.y) out.push_back({float(current.x), float(current.y), float(to.x), float(to.y)});
        extend(to);
        current = to;
    }
    void move(BLPoint to) { close(); start = current = to; open = true; extend(to); }
    void close() { if (open && (current.x != start.x || current.y != start.y)) line(start); current = start; }
    static double length(BLPoint p) { return std::hypot(p.x, p.y); }
    void quad(BLPoint c, BLPoint e) {
        const double m = length({current.x - 2 * c.x + e.x, current.y - 2 * c.y + e.y});
        const int n = std::clamp(int(std::ceil(std::sqrt(.25 * m / tolerance))), 1, 256);
        const BLPoint s = current;
        for (int i = 1; i <= n; ++i) {
            const double t = double(i) / n, u = 1 - t;
            line({u * u * s.x + 2 * u * t * c.x + t * t * e.x, u * u * s.y + 2 * u * t * c.y + t * t * e.y});
        }
    }
    void conic(BLPoint c, double w, BLPoint e) {
        const double m = length({current.x - 2 * c.x + e.x, current.y - 2 * c.y + e.y}) * std::max(1., w);
        const int n = std::clamp(int(std::ceil(2 * std::sqrt(.25 * m / tolerance))), 2, 512);
        const BLPoint s = current;
        for (int i = 1; i <= n; ++i) {
            const double t = double(i) / n, u = 1 - t;
            const double a = u * u, b = 2 * w * u * t, d = t * t, sum = a + b + d;
            line({(a * s.x + b * c.x + d * e.x) / sum, (a * s.y + b * c.y + d * e.y) / sum});
        }
    }
    void cubic(BLPoint c1, BLPoint c2, BLPoint e) {
        const double m = std::max(length({current.x - 2 * c1.x + c2.x, current.y - 2 * c1.y + c2.y}),
                                  length({c1.x - 2 * c2.x + e.x, c1.y - 2 * c2.y + e.y}));
        const int n = std::clamp(int(std::ceil(std::sqrt(.75 * m / tolerance))), 1, 512);
        const BLPoint s = current;
        for (int i = 1; i <= n; ++i) {
            const double t = double(i) / n, u = 1 - t;
            const double a = u * u * u, b = 3 * u * u * t, cc = 3 * u * t * t, d = t * t * t;
            line({a * s.x + b * c1.x + cc * c2.x + d * e.x, a * s.y + b * c1.y + cc * c2.y + d * e.y});
        }
    }
};

BLPoint map(const BLMatrix2D& m, BLPoint p) { return {p.x * m.m00 + p.y * m.m10 + m.m20, p.x * m.m01 + p.y * m.m11 + m.m21}; }

// Flattens `path`, transformed by `m`, into device-space segments.
GpuRenderer::Box flatten(const BLPath& path, const BLMatrix2D& m, std::vector<GpuRenderer::Edge>& out) {
    out.clear();
    Flattener f{out};
    const auto* cmd = path.command_data();
    const auto* v = path.vertex_data();
    const std::size_t size = path.size();
    for (std::size_t i = 0; i < size; ++i) {
        switch (cmd[i]) {
        case BL_PATH_CMD_MOVE: f.move(map(m, v[i])); break;
        case BL_PATH_CMD_ON: if (!f.open) f.move(map(m, v[i])); else f.line(map(m, v[i])); break;
        case BL_PATH_CMD_QUAD:
            if (i + 1 < size) { f.quad(map(m, v[i]), map(m, v[i + 1])); ++i; }
            break;
        case BL_PATH_CMD_CONIC:
            if (i + 2 < size) { f.conic(map(m, v[i]), v[i + 1].x, map(m, v[i + 2])); i += 2; }
            break;
        case BL_PATH_CMD_CUBIC:
            if (i + 2 < size) { f.cubic(map(m, v[i]), map(m, v[i + 1]), map(m, v[i + 2])); i += 2; }
            break;
        case BL_PATH_CMD_CLOSE: f.close(); break;
        default: break;
        }
    }
    f.close();
    return f.box;
}

std::array<float, 4> premultiplied(BLRgba32 c, double alpha = 1) {
    const float a = float(c.a()) / 255.f * float(alpha);
    return {float(c.r()) / 255.f * a, float(c.g()) / 255.f * a, float(c.b()) / 255.f * a, a};
}

std::array<float, 9> columnMajor(const BLMatrix2D& m) {
    // Maps (x, y, 1) to (x', y', 1); column-major for glUniformMatrix3fv.
    return {float(m.m00), float(m.m01), 0.f, float(m.m10), float(m.m11), 0.f, float(m.m20), float(m.m21), 1.f};
}

BLMatrix2D inverse(const BLMatrix2D& m) {
    BLMatrix2D out = BLMatrix2D::make_identity();
    BLMatrix2D::invert(out, m);
    return out;
}

// 256 premultiplied entries. Stops are interpolated unpremultiplied, then
// premultiplied, as Blend2D does for its gradient tables.
std::vector<std::uint8_t> buildLut(const BLGradient& g) {
    std::vector<std::uint8_t> lut(256 * 4);
    const auto* stops = g.stops();
    const std::size_t count = g.size();
    for (int i = 0; i < 256; ++i) {
        const double t = i / 255.;
        double rgba[4]{};
        if (count == 0) {
        } else if (t <= stops[0].offset) {
            const auto& c = stops[0].rgba;
            rgba[0] = c.r(); rgba[1] = c.g(); rgba[2] = c.b(); rgba[3] = c.a();
        } else if (t >= stops[count - 1].offset) {
            const auto& c = stops[count - 1].rgba;
            rgba[0] = c.r(); rgba[1] = c.g(); rgba[2] = c.b(); rgba[3] = c.a();
        } else {
            std::size_t k = 0;
            while (k + 1 < count && stops[k + 1].offset < t) ++k;
            const auto& a = stops[k];
            const auto& b = stops[std::min(k + 1, count - 1)];
            const double span = b.offset - a.offset, f = span > 0 ? (t - a.offset) / span : 0;
            rgba[0] = a.rgba.r() + (double(b.rgba.r()) - a.rgba.r()) * f;
            rgba[1] = a.rgba.g() + (double(b.rgba.g()) - a.rgba.g()) * f;
            rgba[2] = a.rgba.b() + (double(b.rgba.b()) - a.rgba.b()) * f;
            rgba[3] = a.rgba.a() + (double(b.rgba.a()) - a.rgba.a()) * f;
        }
        const double alpha = rgba[3] / 65535.;
        for (int c = 0; c < 3; ++c) lut[std::size_t(i) * 4 + std::size_t(c)] = std::uint8_t(std::lround(rgba[c] / 65535. * alpha * 255.));
        lut[std::size_t(i) * 4 + 3] = std::uint8_t(std::lround(alpha * 255.));
    }
    return lut;
}

std::uint64_t hashGradient(const BLGradient& g) {
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&](const void* data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) { h ^= static_cast<const std::uint8_t*>(data)[i]; h *= 1099511628211ull; }
    };
    mix(g.stops(), g.size() * sizeof(BLGradientStop));
    return h;
}
} // namespace

GpuTarget::GpuTarget(GpuRenderer& renderer) : r_(renderer) {
    state_.clip = {0, 0, double(renderer.width()), double(renderer.height())};
}

void GpuTarget::save() { stack_.push_back(state_); }
void GpuTarget::restore() {
    if (stack_.empty()) return;
    state_ = stack_.back();
    stack_.pop_back();
}

void GpuTarget::clip_to_rect(const BLRect& r) {
    // The transformed rectangle's bounding box, like an axis-aligned clip.
    const BLPoint corners[]{map(state_.m, {r.x, r.y}), map(state_.m, {r.x + r.w, r.y}), map(state_.m, {r.x, r.y + r.h}),
                            map(state_.m, {r.x + r.w, r.y + r.h})};
    double x0 = corners[0].x, y0 = corners[0].y, x1 = x0, y1 = y0;
    for (const auto& p : corners) { x0 = std::min(x0, p.x); y0 = std::min(y0, p.y); x1 = std::max(x1, p.x); y1 = std::max(y1, p.y); }
    auto& c = state_.clip;
    c = {std::max(c.x0, x0), std::max(c.y0, y0), std::min(c.x1, x1), std::min(c.y1, y1)};
    if (c.x1 < c.x0) c.x1 = c.x0;
    if (c.y1 < c.y0) c.y1 = c.y0;
}

bool GpuTarget::paintFor(const Brush& brush, GpuRenderer::Paint& paint) {
    if (brush.kind == Brush::Kind::solid) {
        paint.kind = GpuRenderer::Paint::Kind::solid;
        paint.color = premultiplied(brush.color);
        return brush.color.a() != 0;
    }
    if (brush.kind == Brush::Kind::gradient) {
        const auto& g = *brush.gradient;
        if (g.size() == 0) return false;
        BLMatrix2D toGradient = g.transform();
        toGradient.post_transform(state_.m);
        paint.toPaint = columnMajor(inverse(toGradient));
        paint.extend = g.extend_mode() == BL_EXTEND_MODE_REPEAT ? 1 : g.extend_mode() == BL_EXTEND_MODE_REFLECT ? 2 : 0;
        switch (g.type()) {
        case BL_GRADIENT_TYPE_LINEAR: {
            const auto& v = g.linear();
            paint.kind = GpuRenderer::Paint::Kind::linear;
            paint.values = {float(v.x0), float(v.y0), float(v.x1), float(v.y1), 0, 0};
            break;
        }
        case BL_GRADIENT_TYPE_RADIAL: {
            const auto& v = g.radial();
            paint.kind = GpuRenderer::Paint::Kind::radial;
            paint.values = {float(v.x0), float(v.y0), float(v.x1), float(v.y1), float(v.r0), 0};
            break;
        }
        case BL_GRADIENT_TYPE_CONIC: {
            const auto& v = g.conic();
            paint.kind = GpuRenderer::Paint::Kind::conic;
            paint.values = {float(v.x0), float(v.y0), float(v.angle), float(v.repeat), 0, 0};
            break;
        }
        default: return false;
        }
        auto& lut = luts_[hashGradient(g)];
        if (lut.empty()) lut = buildLut(g);
        paint.lut = &lut;
        return true;
    }
    const auto& p = *brush.pattern;
    const auto image = p.get_image();
    const auto area = p.area();
    paint.kind = GpuRenderer::Paint::Kind::pattern;
    paint.texture = r_.texture(image);
    if (!paint.texture || area.w < 1 || area.h < 1) return false;
    paint.area = {float(area.x), float(area.y), float(area.w), float(area.h)};
    BLMatrix2D toPattern = p.transform();
    toPattern.post_transform(state_.m);
    paint.toPaint = columnMajor(inverse(toPattern));
    paint.extend = p.extend_mode() == BL_EXTEND_MODE_REPEAT ? 1 : p.extend_mode() == BL_EXTEND_MODE_REFLECT ? 2 : 0;
    paint.nearest = state_.quality == BL_PATTERN_QUALITY_NEAREST;
    return true;
}

void GpuTarget::fillDevice(const BLPath& path, const Brush& brush, bool evenOdd) {
    GpuRenderer::Paint paint;
    if (!paintFor(brush, paint)) return;
    const auto box = flatten(path, state_.m, edges_);
    if (edges_.empty()) return;
    r_.fill(edges_, box, state_.clip, paint, float(std::clamp(state_.alpha, 0., 1.)), state_.op, evenOdd);
}

void GpuTarget::strokeUser(const BLPath& path, const Brush& brush) {
    if (!(state_.stroke.width > 0)) return;
    BLPath outline;
    if (outline.add_stroked_path(path, state_.stroke, bl_default_approximation_options) != BL_SUCCESS) return;
    fillDevice(outline, brush);
}

void GpuTarget::fill_rect(const BLRect& r, const Brush& b) { BLPath p; p.add_rect(r); fillDevice(p, b); }
void GpuTarget::fill_round_rect(const BLRoundRect& r, const Brush& b) { BLPath p; p.add_round_rect(r); fillDevice(p, b); }
void GpuTarget::fill_circle(const BLCircle& c, const Brush& b) { BLPath p; p.add_circle(c); fillDevice(p, b); }
void GpuTarget::fill_ellipse(const BLEllipse& e, const Brush& b) { BLPath p; p.add_ellipse(e); fillDevice(p, b); }
void GpuTarget::fill_path(const BLPath& path, const Brush& b) { fillDevice(path, b); }
void GpuTarget::stroke_path(const BLPath& path, const Brush& b) { strokeUser(path, b); }
void GpuTarget::stroke_round_rect(const BLRoundRect& r, const Brush& b) { BLPath p; p.add_round_rect(r); strokeUser(p, b); }
void GpuTarget::stroke_line(double x0, double y0, double x1, double y1, const Brush& b) {
    BLPath p;
    p.move_to(x0, y0);
    p.line_to(x1, y1);
    strokeUser(p, b);
}
void GpuTarget::stroke_ellipse(const BLEllipse& e, const Brush& b) { BLPath p; p.add_ellipse(e); strokeUser(p, b); }
void GpuTarget::stroke_circle(const BLCircle& c, const Brush& b) { BLPath p; p.add_circle(c); strokeUser(p, b); }

void GpuTarget::fill_utf8_text(const BLPoint& origin, const BLFont& font, const char* text, std::size_t size, const Brush& b) {
    BLGlyphBuffer glyphs;
    if (glyphs.set_utf8_text(text, size) != BL_SUCCESS || font.shape(glyphs) != BL_SUCCESS) return;
    BLPath outlines;
    if (font.get_glyph_run_outlines(glyphs.glyph_run(), BLMatrix2D::make_translation(origin.x, origin.y), outlines) != BL_SUCCESS) return;
    fillDevice(outlines, b);
}

void GpuTarget::blit_image(const BLRect& r, const BLImage& image) {
    blit_image(r, image, BLRectI(0, 0, image.width(), image.height()));
}
void GpuTarget::blit_image(const BLRect& r, const BLImage& image, const BLRectI& area) {
    if (area.w < 1 || area.h < 1 || !(r.w > 0) || !(r.h > 0)) return;
    BLPattern pattern(image, area, BL_EXTEND_MODE_PAD, BLMatrix2D(r.w / area.w, 0, 0, r.h / area.h, r.x, r.y));
    BLPath p;
    p.add_rect(r);
    fillDevice(p, pattern);
}

} // namespace cell::ui::detail
