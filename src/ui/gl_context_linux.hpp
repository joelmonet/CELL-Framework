// Original Cell Framework implementation; see LICENSE.
#pragma once
// An OpenGL 3.3 core context through GLX, for the GPU canvas. libGL is
// opened at run time. Offscreen contexts draw into a small pbuffer and are
// used by tests and offscreen renders; window contexts present to an X11
// window whose visual matches a GLX configuration.
#include "gpu_gl.hpp"
#include <memory>
#include <string>

namespace cell::ui::detail {
class GlxContext {
public:
    // `display` is borrowed and must outlive the context. A null display
    // opens (and owns) the default one.
    static std::unique_ptr<GlxContext> offscreen(void* display, std::string& error);
    static std::unique_ptr<GlxContext> forWindow(void* display, unsigned long window, std::string& error);
    ~GlxContext();
    GlxContext(const GlxContext&) = delete;
    GlxContext& operator=(const GlxContext&) = delete;
    bool makeCurrent();
    void swapBuffers();
    // 0: never wait for vertical blank (the host's GUI thread must not block).
    void setSwapInterval(int);
    // For gl::Functions::load.
    static void* proc(const char* name, void* self);
    const gl::Functions& functions() const noexcept { return gl_; }
private:
    GlxContext() = default;
    bool create(void* display, unsigned long window, std::string& error);
    struct Native;
    std::unique_ptr<Native> native_;
    gl::Functions gl_;
};
} // namespace cell::ui::detail
