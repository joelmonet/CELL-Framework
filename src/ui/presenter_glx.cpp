// Original Cell Framework implementation; see LICENSE.
// OpenGL presentation for X11 windows. Canvas still rasterizes with Blend2D;
// this presenter keeps the frame in a GPU texture, uploads only the dirty
// rectangles and draws one textured quad per frame. Everything happens on the
// host's GUI thread, and any GL context the host had current is restored
// before returning.
#include "presenter_glx.hpp"
#include <X11/Xutil.h>
#include <dlfcn.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace cell::ui::detail {
namespace {

using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLfloat = float;
using GLdouble = double;
using GLbitfield = unsigned int;
using GLXFBConfig = struct __GLXFBConfigRec*;
using GLXContext = struct __GLXcontextRec*;
using GLXWindow = XID;
using GLXDrawable = XID;

constexpr int glxVisualId = 0x800B, glxDoubleBuffer = 5, glxDrawableType = 0x8010, glxRenderType = 0x8011;
constexpr int glxWindowBit = 1, glxRgbaBit = 1, glxRgbaType = 0x8014;
constexpr GLenum glTexture2D = 0x0DE1, glBlend = 0x0BE2, glDepthTest = 0x0B71, glQuads = 0x0007;
constexpr GLenum glBgra = 0x80E1, glRgba8 = 0x8058, glUnsignedInt8888Rev = 0x8367, glUnsignedByte = 0x1401;
constexpr GLenum glNearest = 0x2600, glMinFilter = 0x2801, glMagFilter = 0x2800, glWrapS = 0x2802, glWrapT = 0x2803, glClampToEdge = 0x812F;
constexpr GLenum glUnpackRowLength = 0x0CF2, glUnpackSkipRows = 0x0CF3, glUnpackSkipPixels = 0x0CF4, glUnpackAlignment = 0x0CF5, glPackAlignment = 0x0D05;
constexpr GLenum glProjection = 0x1701, glModelview = 0x1700, glTextureEnv = 0x2300, glTextureEnvMode = 0x2200, glReplace = 0x1E01;
constexpr GLenum glMaxTextureSize = 0x0D33, glBack = 0x0405, glRenderer = 0x1F01, glNoError = 0;

struct Gl {
    void* library{};
    // GLX
    Bool (*queryExtension)(Display*, int*, int*){};
    GLXFBConfig* (*getFBConfigs)(Display*, int, int*){};
    int (*getFBConfigAttrib)(Display*, GLXFBConfig, int, int*){};
    GLXContext (*createNewContext)(Display*, GLXFBConfig, int, GLXContext, Bool){};
    GLXWindow (*createWindow)(Display*, GLXFBConfig, ::Window, const int*){};
    void (*destroyWindow)(Display*, GLXWindow){};
    void (*destroyContext)(Display*, GLXContext){};
    Bool (*makeContextCurrent)(Display*, GLXDrawable, GLXDrawable, GLXContext){};
    void (*swapBuffers)(Display*, GLXDrawable){};
    GLXContext (*currentContext)(){};
    GLXDrawable (*currentDrawable)(){};
    GLXDrawable (*currentReadDrawable)(){};
    Display* (*currentDisplay)(){};
    void* (*getProcAddress)(const unsigned char*){};
    // GL 1.1
    void (*viewport)(GLint, GLint, GLsizei, GLsizei){};
    void (*genTextures)(GLsizei, GLuint*){};
    void (*deleteTextures)(GLsizei, const GLuint*){};
    void (*bindTexture)(GLenum, GLuint){};
    void (*texParameteri)(GLenum, GLenum, GLint){};
    void (*texEnvi)(GLenum, GLenum, GLint){};
    void (*texImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*){};
    void (*texSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*){};
    void (*pixelStorei)(GLenum, GLint){};
    void (*enable)(GLenum){};
    void (*disable)(GLenum){};
    void (*matrixMode)(GLenum){};
    void (*loadIdentity)(){};
    void (*ortho)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble){};
    void (*begin)(GLenum){};
    void (*end)(){};
    void (*texCoord2f)(GLfloat, GLfloat){};
    void (*vertex2f)(GLfloat, GLfloat){};
    void (*readBuffer)(GLenum){};
    void (*readPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*){};
    void (*finish)(){};
    GLenum (*getError)(){};
    void (*getIntegerv)(GLenum, GLint*){};
    const unsigned char* (*getString)(GLenum){};

    template <class F> bool load(F& target, const char* name) {
        target = reinterpret_cast<F>(dlsym(library, name));
        return target != nullptr;
    }
    bool open(std::string& failure) {
        // libGL.so.1 is the stable runtime name (libglvnd and legacy Mesa).
        library = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!library) { failure = "libGL.so.1 is not available"; return false; }
        const bool ok = load(queryExtension, "glXQueryExtension") && load(getFBConfigs, "glXGetFBConfigs") &&
            load(getFBConfigAttrib, "glXGetFBConfigAttrib") && load(createNewContext, "glXCreateNewContext") &&
            load(createWindow, "glXCreateWindow") && load(destroyWindow, "glXDestroyWindow") &&
            load(destroyContext, "glXDestroyContext") && load(makeContextCurrent, "glXMakeContextCurrent") &&
            load(swapBuffers, "glXSwapBuffers") && load(currentContext, "glXGetCurrentContext") &&
            load(currentDrawable, "glXGetCurrentDrawable") && load(currentReadDrawable, "glXGetCurrentReadDrawable") &&
            load(currentDisplay, "glXGetCurrentDisplay") && load(getProcAddress, "glXGetProcAddressARB") &&
            load(viewport, "glViewport") && load(genTextures, "glGenTextures") && load(deleteTextures, "glDeleteTextures") &&
            load(bindTexture, "glBindTexture") && load(texParameteri, "glTexParameteri") && load(texEnvi, "glTexEnvi") &&
            load(texImage2D, "glTexImage2D") && load(texSubImage2D, "glTexSubImage2D") && load(pixelStorei, "glPixelStorei") &&
            load(enable, "glEnable") && load(disable, "glDisable") && load(matrixMode, "glMatrixMode") &&
            load(loadIdentity, "glLoadIdentity") && load(ortho, "glOrtho") && load(begin, "glBegin") && load(end, "glEnd") &&
            load(texCoord2f, "glTexCoord2f") && load(vertex2f, "glVertex2f") && load(readBuffer, "glReadBuffer") &&
            load(readPixels, "glReadPixels") && load(finish, "glFinish") && load(getError, "glGetError") &&
            load(getIntegerv, "glGetIntegerv") && load(getString, "glGetString");
        if (!ok) failure = "libGL.so.1 lacks a required GLX or OpenGL 1.1 entry point";
        return ok;
    }
    // libGL is intentionally never unloaded: several drivers register
    // process-wide state and crash if the library disappears while the host
    // still runs. dlopen's reference count keeps one mapping per process.
};

// GLX reports some failures as asynchronous X errors, and Xlib's default
// handler terminates the process. Cell does not keep a process-wide handler:
// one is installed only around GLX calls, chains every error that belongs to
// another connection to the previous handler, and is removed before return.
struct ErrorTrap {
    static thread_local Display* watched;
    static thread_local int captured;
    static thread_local XErrorHandler previous;
    static int handler(Display* display, XErrorEvent* error) {
        if (display == watched) { if (!captured) captured = error->error_code; return 0; }
        return previous ? previous(display, error) : 0;
    }
    Display* display;
    Display* outerWatched;
    int outerCaptured;
    bool nested;
    explicit ErrorTrap(Display* d) : display(d), outerWatched(watched), outerCaptured(captured), nested(watched != nullptr) {
        XSync(display, False);
        watched = display;
        captured = 0;
        // A nested trap reuses the installed handler; reinstalling it would
        // make the handler its own "previous" and loop on foreign errors.
        if (!nested) previous = XSetErrorHandler(handler);
    }
    // Waits for the server to process every request issued under the trap.
    int finish() {
        XSync(display, False);
        return captured;
    }
    ~ErrorTrap() {
        XSync(display, False);
        if (!nested) { XSetErrorHandler(previous); previous = nullptr; }
        watched = outerWatched;
        // An error inside a nested trap is still an error for the outer one.
        if (!outerCaptured) outerCaptured = captured;
        captured = outerCaptured;
    }
};
thread_local Display* ErrorTrap::watched = nullptr;
thread_local int ErrorTrap::captured = 0;
thread_local XErrorHandler ErrorTrap::previous = nullptr;

class GlxPresenter final : public Presenter {
public:
    GlxPresenter(Display* display, ::Window window) : display_(display), window_(window) {}
    ~GlxPresenter() override { destroy(); }

    bool create(int width, int height, std::string& failure) {
        if (!gl_.open(failure)) return false;
        int errorBase{}, eventBase{};
        if (!gl_.queryExtension(display_, &errorBase, &eventBase)) { failure = "the X server has no GLX extension"; return false; }
        XWindowAttributes attributes{};
        if (!XGetWindowAttributes(display_, window_, &attributes) || !attributes.visual) { failure = "window attributes unavailable"; return false; }
        const auto visualId = XVisualIDFromVisual(attributes.visual);
        // The GLX drawable must use the window's own visual, which an
        // embedding host chose. Picking any other configuration is a BadMatch.
        int count{};
        GLXFBConfig* configs = gl_.getFBConfigs(display_, XScreenNumberOfScreen(attributes.screen), &count);
        GLXFBConfig chosen{};
        for (int i = 0; configs && i < count && !chosen; ++i) {
            int visual{}, doubleBuffer{}, drawable{}, render{};
            gl_.getFBConfigAttrib(display_, configs[i], glxVisualId, &visual);
            gl_.getFBConfigAttrib(display_, configs[i], glxDoubleBuffer, &doubleBuffer);
            gl_.getFBConfigAttrib(display_, configs[i], glxDrawableType, &drawable);
            gl_.getFBConfigAttrib(display_, configs[i], glxRenderType, &render);
            if (VisualID(visual) == visualId && doubleBuffer && (drawable & glxWindowBit) && (render & glxRgbaBit)) chosen = configs[i];
        }
        if (configs) XFree(configs);
        if (!chosen) { failure = "no double-buffered GLX configuration matches the window visual"; return false; }
        {
            ErrorTrap trap(display_);
            context_ = gl_.createNewContext(display_, chosen, glxRgbaType, nullptr, True);
            if (context_) drawable_ = gl_.createWindow(display_, chosen, window_, nullptr);
            if (const int error = trap.finish(); error || !context_ || !drawable_) {
                failure = "GLX context or window creation failed (X error " + std::to_string(error) + ")";
                destroy();
                return false;
            }
        }
        Current current(*this);
        if (!current.ok) { failure = "could not make the GLX context current"; destroy(); return false; }
        // Never block the host's GUI thread on vertical sync. Cell paces frames
        // with its own timer, and other plug-ins share this thread.
        using SwapIntervalExt = void (*)(Display*, GLXDrawable, int);
        using SwapIntervalMesa = int (*)(unsigned);
        if (auto ext = reinterpret_cast<SwapIntervalExt>(gl_.getProcAddress(reinterpret_cast<const unsigned char*>("glXSwapIntervalEXT"))))
            ext(display_, drawable_, 0);
        else if (auto mesa = reinterpret_cast<SwapIntervalMesa>(gl_.getProcAddress(reinterpret_cast<const unsigned char*>("glXSwapIntervalMESA"))))
            mesa(0);
        gl_.getIntegerv(glMaxTextureSize, &maxTexture_);
        if (const auto* renderer = gl_.getString(glRenderer)) name_ = std::string("OpenGL (GLX, ") + reinterpret_cast<const char*>(renderer) + ")";
        gl_.genTextures(1, &texture_);
        if (!texture_) { failure = "texture allocation failed"; return false; }
        gl_.bindTexture(glTexture2D, texture_);
        gl_.texParameteri(glTexture2D, glMinFilter, GLint(glNearest));
        gl_.texParameteri(glTexture2D, glMagFilter, GLint(glNearest));
        gl_.texParameteri(glTexture2D, glWrapS, GLint(glClampToEdge));
        gl_.texParameteri(glTexture2D, glWrapT, GLint(glClampToEdge));
        if (!allocate(width, height)) { failure = "the surface exceeds the GPU texture limit"; return false; }
        return gl_.getError() == glNoError;
    }

    const char* name() const noexcept override { return name_.c_str(); }
    bool gpu() const noexcept override { return true; }

    bool resize(int width, int height) override {
        if (failed_) return false;
        Current current(*this);
        return current.ok && allocate(width, height);
    }

    bool present(const FrameView& frame, std::span<const PixelRect> dirty) override {
        if (failed_ || frame.width != width_ || frame.height != height_ || frame.stride % 4) return false;
        ErrorTrap trap(display_);
        {
            Current current(*this);
            if (!current.ok) return fail();
            upload(frame, dirty);
            draw();
            gl_.swapBuffers(display_, drawable_);
            if (gl_.getError() != glNoError) return fail();
        }
        // Catches a vanished window or parent before the next frame.
        if (trap.finish()) return fail();
        return true;
    }

    bool readBack(std::vector<std::uint32_t>& pixels, int& width, int& height) override {
        if (failed_) return false;
        Current current(*this);
        if (!current.ok) return false;
        draw();
        gl_.finish();
        width = width_;
        height = height_;
        std::vector<std::uint32_t> bottomUp(std::size_t(width_) * std::size_t(height_));
        gl_.pixelStorei(glPackAlignment, 4);
        gl_.readBuffer(glBack);
        gl_.readPixels(0, 0, width_, height_, glBgra, glUnsignedInt8888Rev, bottomUp.data());
        pixels.resize(bottomUp.size());
        for (int y = 0; y < height_; ++y)
            std::memcpy(pixels.data() + std::size_t(y) * std::size_t(width_),
                        bottomUp.data() + std::size_t(height_ - 1 - y) * std::size_t(width_), std::size_t(width_) * 4);
        return gl_.getError() == glNoError;
    }

private:
    // Makes this presenter's context current and restores the caller's
    // context, drawables and display afterwards.
    struct Current {
        GlxPresenter& owner;
        Display* display;
        GLXDrawable draw, read;
        GLXContext context;
        bool ok{};
        explicit Current(GlxPresenter& p) : owner(p), display(p.gl_.currentDisplay()), draw(p.gl_.currentDrawable()),
            read(p.gl_.currentReadDrawable()), context(p.gl_.currentContext()) {
            ok = p.context_ && p.drawable_ && p.gl_.makeContextCurrent(p.display_, p.drawable_, p.drawable_, p.context_);
        }
        ~Current() {
            if (context && display) owner.gl_.makeContextCurrent(display, draw, read, context);
            else owner.gl_.makeContextCurrent(owner.display_, 0, 0, nullptr);
        }
    };

    bool allocate(int width, int height) {
        if (width < 1 || height < 1 || width > maxTexture_ || height > maxTexture_) return false;
        width_ = width;
        height_ = height;
        gl_.bindTexture(glTexture2D, texture_);
        gl_.texImage2D(glTexture2D, 0, GLint(glRgba8), width, height, 0, glBgra, glUnsignedInt8888Rev, nullptr);
        return gl_.getError() == glNoError;
    }

    void upload(const FrameView& frame, std::span<const PixelRect> dirty) {
        gl_.bindTexture(glTexture2D, texture_);
        gl_.pixelStorei(glUnpackAlignment, 4);
        gl_.pixelStorei(glUnpackRowLength, GLint(frame.stride / 4));
        for (const auto& rect : dirty) {
            const auto r = intersect(rect, {0, 0, frame.width, frame.height});
            if (r.empty()) continue;
            gl_.pixelStorei(glUnpackSkipPixels, r.x);
            gl_.pixelStorei(glUnpackSkipRows, r.y);
            gl_.texSubImage2D(glTexture2D, 0, r.x, r.y, r.width, r.height, glBgra, glUnsignedInt8888Rev, frame.pixels);
        }
        gl_.pixelStorei(glUnpackSkipPixels, 0);
        gl_.pixelStorei(glUnpackSkipRows, 0);
        gl_.pixelStorei(glUnpackRowLength, 0);
    }

    // Flip-model back buffers have undefined contents after a swap, so the
    // whole texture is drawn every frame. That is one quad: the cost that
    // scales with change is the upload above.
    void draw() {
        gl_.viewport(0, 0, width_, height_);
        gl_.disable(glBlend);
        gl_.disable(glDepthTest);
        gl_.enable(glTexture2D);
        gl_.bindTexture(glTexture2D, texture_);
        gl_.texEnvi(glTextureEnv, glTextureEnvMode, GLint(glReplace));
        gl_.matrixMode(glProjection);
        gl_.loadIdentity();
        gl_.ortho(0, width_, height_, 0, -1, 1);
        gl_.matrixMode(glModelview);
        gl_.loadIdentity();
        const auto w = GLfloat(width_), h = GLfloat(height_);
        gl_.begin(glQuads);
        gl_.texCoord2f(0, 0); gl_.vertex2f(0, 0);
        gl_.texCoord2f(1, 0); gl_.vertex2f(w, 0);
        gl_.texCoord2f(1, 1); gl_.vertex2f(w, h);
        gl_.texCoord2f(0, 1); gl_.vertex2f(0, h);
        gl_.end();
    }

    bool fail() {
        failed_ = true;
        return false;
    }

    void destroy() {
        if (!gl_.library) return;
        ErrorTrap trap(display_);
        if (texture_ && context_ && drawable_) {
            Current current(*this);
            if (current.ok) gl_.deleteTextures(1, &texture_);
        }
        texture_ = 0;
        if (drawable_) gl_.destroyWindow(display_, drawable_);
        if (context_) gl_.destroyContext(display_, context_);
        drawable_ = 0;
        context_ = nullptr;
        (void)trap.finish();
    }

    Gl gl_;
    Display* display_;
    ::Window window_;
    GLXContext context_{};
    GLXWindow drawable_{};
    GLuint texture_{};
    GLint maxTexture_{};
    int width_{}, height_{};
    bool failed_{};
    std::string name_ = "OpenGL (GLX)";
};

} // namespace

std::unique_ptr<Presenter> createGlxPresenter(Display* display, ::Window window, int width, int height, std::string& failure) {
    auto presenter = std::make_unique<GlxPresenter>(display, window);
    if (!presenter->create(width, height, failure)) {
        if (failure.empty()) failure = "OpenGL initialization failed";
        return nullptr;
    }
    return presenter;
}

} // namespace cell::ui::detail
