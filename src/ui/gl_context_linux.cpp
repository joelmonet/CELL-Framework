// Original Cell Framework implementation; see LICENSE.
#include "gl_context_linux.hpp"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dlfcn.h>
#include <cstring>

namespace cell::ui::detail {
namespace {
// GLX types and tokens, as published in the GLX 1.4 and
// GLX_ARB_create_context specifications.
using FBConfig = struct FBConfigRecord*;
using Context = struct ContextRecord*;
using Drawable = XID;
constexpr int drawableType = 0x8010, renderType = 0x8011, rgbaBit = 1, windowBit = 1, pbufferBit = 4;
constexpr int redSize = 8, greenSize = 9, blueSize = 10, alphaSize = 11, doubleBuffer = 5, visualId = 0x800B;
constexpr int pbufferWidth = 0x8041, pbufferHeight = 0x8040;
constexpr int contextMajor = 0x2091, contextMinor = 0x2092, profileMask = 0x9126, coreProfile = 1;

struct Glx {
    void* library{};
    FBConfig* (*chooseFBConfig)(Display*, int, const int*, int*){};
    int (*getFBConfigAttrib)(Display*, FBConfig, int, int*){};
    Drawable (*createPbuffer)(Display*, FBConfig, const int*){};
    void (*destroyPbuffer)(Display*, Drawable){};
    Drawable (*createWindow)(Display*, FBConfig, ::Window, const int*){};
    void (*destroyWindow)(Display*, Drawable){};
    void (*destroyContext)(Display*, Context){};
    Bool (*makeContextCurrent)(Display*, Drawable, Drawable, Context){};
    void (*swapBuffers)(Display*, Drawable){};
    void* (*getProcAddress)(const unsigned char*){};
    Context (*createContextAttribs)(Display*, FBConfig, Context, Bool, const int*){};
    Glx() {
        library = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!library) return;
        const auto load = [&](auto& f, const char* name) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(library, name)); };
        load(chooseFBConfig, "glXChooseFBConfig");
        load(getFBConfigAttrib, "glXGetFBConfigAttrib");
        load(createPbuffer, "glXCreatePbuffer");
        load(destroyPbuffer, "glXDestroyPbuffer");
        load(createWindow, "glXCreateWindow");
        load(destroyWindow, "glXDestroyWindow");
        load(destroyContext, "glXDestroyContext");
        load(makeContextCurrent, "glXMakeContextCurrent");
        load(swapBuffers, "glXSwapBuffers");
        load(getProcAddress, "glXGetProcAddressARB");
        if (getProcAddress)
            createContextAttribs = reinterpret_cast<decltype(createContextAttribs)>(getProcAddress(reinterpret_cast<const unsigned char*>("glXCreateContextAttribsARB")));
    }
    bool usable() const noexcept {
        return chooseFBConfig && getFBConfigAttrib && createPbuffer && destroyPbuffer && createWindow && destroyWindow && destroyContext &&
               makeContextCurrent && swapBuffers && getProcAddress && createContextAttribs;
    }
};
// libGL stays loaded for the life of the process (drivers keep global state).
const Glx& glx() { static const Glx value; return value; }

// Context creation failures arrive as X errors; trap them for this call only.
thread_local int trapped = 0;
int trap(Display*, XErrorEvent* event) { trapped = event->error_code ? event->error_code : 1; return 0; }
} // namespace

struct GlxContext::Native {
    Display* display{};
    bool ownsDisplay{};
    Drawable drawable{};
    bool pbuffer{};
    Context context{};
};

std::unique_ptr<GlxContext> GlxContext::offscreen(void* display, std::string& error) {
    std::unique_ptr<GlxContext> result(new GlxContext);
    if (!result->create(display, 0, error)) return nullptr;
    return result;
}
std::unique_ptr<GlxContext> GlxContext::forWindow(void* display, unsigned long window, std::string& error) {
    if (!display || !window) { error = "no window"; return nullptr; }
    std::unique_ptr<GlxContext> result(new GlxContext);
    if (!result->create(display, window, error)) return nullptr;
    return result;
}

bool GlxContext::create(void* displayPointer, unsigned long window, std::string& error) {
    const auto& g = glx();
    if (!g.usable()) { error = "libGL.so.1 with GLX 1.3 and GLX_ARB_create_context is required"; return false; }
    native_ = std::make_unique<Native>();
    auto& n = *native_;
    n.display = static_cast<Display*>(displayPointer);
    if (!n.display) {
        n.display = XOpenDisplay(nullptr);
        n.ownsDisplay = n.display != nullptr;
    }
    if (!n.display) { error = "no X display"; return false; }
    VisualID wanted = 0;
    if (window) {
        XWindowAttributes attributes{};
        if (!XGetWindowAttributes(n.display, window, &attributes)) { error = "window attributes unavailable"; return false; }
        wanted = XVisualIDFromVisual(attributes.visual);
    }
    const int attributes[]{drawableType, window ? windowBit : pbufferBit, renderType, rgbaBit, redSize, 8, greenSize, 8, blueSize, 8,
                           doubleBuffer, window ? 1 : 0, 0};
    int count = 0;
    FBConfig* configs = g.chooseFBConfig(n.display, DefaultScreen(n.display), attributes, &count);
    FBConfig chosen{};
    for (int i = 0; configs && i < count && !chosen; ++i) {
        int id = 0;
        if (!window || (g.getFBConfigAttrib(n.display, configs[i], visualId, &id) == 0 && VisualID(id) == wanted)) chosen = configs[i];
    }
    if (configs) XFree(configs);
    if (!chosen) { error = window ? "no GLX configuration matches the window's visual" : "no GLX pbuffer configuration"; return false; }

    XSync(n.display, False);
    trapped = 0;
    const auto previous = XSetErrorHandler(trap);
    const int contextAttributes[]{contextMajor, 3, contextMinor, 3, profileMask, coreProfile, 0};
    n.context = g.createContextAttribs(n.display, chosen, nullptr, True, contextAttributes);
    if (n.context) {
        if (window) n.drawable = g.createWindow(n.display, chosen, window, nullptr);
        else {
            const int size[]{pbufferWidth, 16, pbufferHeight, 16, 0};
            n.drawable = g.createPbuffer(n.display, chosen, size);
            n.pbuffer = true;
        }
    }
    XSync(n.display, False);
    XSetErrorHandler(previous);
    if (!n.context || !n.drawable || trapped) { error = "an OpenGL 3.3 core context could not be created"; return false; }
    if (!makeCurrent()) { error = "the OpenGL context could not be made current"; return false; }
    std::string missing;
    if (!gl_.load(&GlxContext::proc, this, missing)) { error = "OpenGL 3.3 entry point missing: " + missing; return false; }
    return true;
}

GlxContext::~GlxContext() {
    if (!native_) return;
    const auto& g = glx();
    auto& n = *native_;
    if (n.display) {
        g.makeContextCurrent(n.display, 0, 0, nullptr);
        if (n.drawable) (n.pbuffer ? g.destroyPbuffer : g.destroyWindow)(n.display, n.drawable);
        if (n.context) g.destroyContext(n.display, n.context);
        if (n.ownsDisplay) XCloseDisplay(n.display);
    }
}

bool GlxContext::makeCurrent() {
    auto& n = *native_;
    return glx().makeContextCurrent(n.display, n.drawable, n.drawable, n.context);
}
void GlxContext::swapBuffers() { glx().swapBuffers(native_->display, native_->drawable); }
void GlxContext::setSwapInterval(int interval) {
    const auto& g = glx();
    using Ext = void (*)(Display*, Drawable, int);
    using Mesa = int (*)(unsigned);
    if (auto ext = reinterpret_cast<Ext>(g.getProcAddress(reinterpret_cast<const unsigned char*>("glXSwapIntervalEXT")))) ext(native_->display, native_->drawable, interval);
    else if (auto mesa = reinterpret_cast<Mesa>(g.getProcAddress(reinterpret_cast<const unsigned char*>("glXSwapIntervalMESA")))) mesa(unsigned(interval));
}
void* GlxContext::proc(const char* name, void*) {
    const auto& g = glx();
    if (void* direct = dlsym(g.library, name)) return direct;
    return g.getProcAddress(reinterpret_cast<const unsigned char*>(name));
}
} // namespace cell::ui::detail
