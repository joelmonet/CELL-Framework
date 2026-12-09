// Original Cell Framework implementation; see LICENSE.
#include "window_wayland.hpp"
#include "accessibility.hpp"
#include "presentation.hpp"
#include "wayland_runtime.hpp"
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace cell::ui::detail {
namespace w = wayland;
using w::Proxy;

namespace {
const w::Client& wl() { return w::client(); }

// The listener tables are arrays of function pointers in event order.
template <class... F> std::array<void (*)(void), sizeof...(F)> listener(F... f) { return {reinterpret_cast<void (*)(void)>(f)...}; }
template <std::size_t N> void listen(Proxy* proxy, std::array<void (*)(void), N>& table, void* data) {
    wl().addListener(proxy, table.data(), data);
}
void destroyProxy(Proxy*& proxy, std::uint32_t opcode = ~0u) {
    if (!proxy) return;
    if (opcode == ~0u) wl().destroy(proxy);
    else wl().marshalFlags(proxy, opcode, nullptr, wl().getVersion(proxy), w::marshalDestroy);
    proxy = nullptr;
}

// Keysyms (the same values as X11 keysyms) to Cell key codes, as on X11.
int cellKey(std::uint32_t sym, bool shift) {
    switch (sym) {
    case 0xff09: case 0xfe20: return 9;
    case 0xff52: return keys::up;
    case 0xff54: return keys::down;
    case 0xff51: return keys::left;
    case 0xff53: return keys::right;
    case 0xff50: return keys::home;
    case 0xff57: return keys::end;
    case 0xff67: return keys::contextMenu;
    case 0xff0d: case 0xff8d: return 13;
    case 0xff1b: return 27;
    case 0xff08: return 8;
    case 0xffff: return 127;
    case 0xff55: return 1010;
    case 0xff56: return 1011;
    default: break;
    }
    if (sym == 0xffc7 && shift) return keys::contextMenu;
    if (sym >= 0xffbe && sym <= 0xffc9) return 1101 + int(sym - 0xffbe);
    return int(sym);
}
// Evdev codes to keysyms (US layout) for when libxkbcommon is missing.
std::uint32_t fallbackSym(std::uint32_t evdev, bool shift) {
    static constexpr const char* rows[]{"1234567890-=", "qwertyuiop[]", "asdfghjkl;'`", "zxcvbnm,./"};
    static constexpr const char* shifted[]{"!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"~", "ZXCVBNM<>?"};
    static constexpr std::uint32_t starts[]{2, 16, 30, 44};
    for (int r = 0; r < 4; ++r) {
        const auto length = std::strlen(rows[r]);
        if (evdev >= starts[r] && evdev < starts[r] + length) return std::uint32_t((shift ? shifted : rows)[r][evdev - starts[r]]);
    }
    switch (evdev) {
    case 1: return 0xff1b; case 14: return 0xff08; case 15: return 0xff09; case 28: return 0xff0d; case 57: return ' ';
    case 103: return 0xff52; case 108: return 0xff54; case 105: return 0xff51; case 106: return 0xff53;
    case 102: return 0xff50; case 107: return 0xff57; case 104: return 0xff55; case 109: return 0xff56; case 111: return 0xffff;
    case 127: return 0xff67;
    default: return evdev >= 59 && evdev <= 68 ? 0xffbe + (evdev - 59) : 0;
    }
}
} // namespace

struct WaylandWindow::State {
    Editor& editor;
    explicit State(Editor& e) : editor(e) {}
    w::Display* display{};
    Proxy *registry{}, *compositor{}, *shm{}, *wmBase{}, *seat{}, *decorations{};
    std::vector<std::pair<Proxy*, int>> outputs;  // output, scale
    std::vector<Proxy*> enteredOutputs;
    Proxy *surface{}, *xdgSurface{}, *toplevel{}, *decoration{}, *frameCallback{};
    Proxy *pointer{}, *keyboard{}, *cursorSurface{};
    void* cursorTheme{};
    std::uint32_t pointerSerial{};
    int cursorType = -1;
    // Shared-memory buffers: whole frames, two in flight at most.
    struct Buffer { Proxy* proxy{}; std::uint32_t* pixels{}; bool busy{}; };
    std::array<Buffer, 2> buffers{};
    void* poolMemory{};
    std::size_t poolSize{};
    int bufferWidth{}, bufferHeight{};
    // Window state.
    bool open{}, visible{}, configured{}, closePending{}, frameReady = true, dirty = true;
    int width{}, height{};               // logical
    int pendingWidth{}, pendingHeight{};
    int minWidth{}, minHeight{}, maxWidth{}, maxHeight{};
    int scale = 1, preferredScale{};
    Surface surfaceBuffer;
    DirtyRegion region, unpresented;
    LayerCompositor layers;
    FramePacing pacing;
    WindowPresentationStats stats;
    SystemAccessibilityWatch systemSettings;
    // Input.
    Point pointerPosition;
    std::uint32_t lastClickTime{};
    Point lastClick;
    void *xkbContext{}, *xkbKeymap{}, *xkbState{};
    bool shift{}, control{}, alt{}, super{};
    std::uint32_t repeatKey{}, repeatSym{};
    int repeatRate = 25, repeatDelay = 600;
    std::chrono::steady_clock::time_point nextRepeat{};

    // --- registry -----------------------------------------------------------
    static void global(void* data, Proxy* registry, std::uint32_t name, const char* interface, std::uint32_t version) {
        auto& s = *static_cast<State*>(data);
        const auto bind = [&](const w::Interface* type, std::uint32_t wanted) {
            const auto v = std::min(version, wanted);
            return wl().marshalFlags(registry, w::op::registryBind, type, v, 0, name, type->name, v, nullptr);
        };
        const std::string_view id(interface);
        if (id == "wl_compositor") s.compositor = bind(wl().compositor, 6);
        else if (id == "wl_shm") s.shm = bind(wl().shm, 1);
        else if (id == "xdg_wm_base") { s.wmBase = bind(&w::xdgWmBase, 2); listen(s.wmBase, wmBaseListener, &s); }
        else if (id == "wl_seat" && !s.seat) { s.seat = bind(wl().seat, 5); listen(s.seat, seatListener, &s); }
        else if (id == "wl_output") { auto* o = bind(wl().output, 2); s.outputs.push_back({o, 1}); listen(o, outputListener, &s); }
        else if (id == "zxdg_decoration_manager_v1") s.decorations = bind(&w::decorationManager, 1);
    }
    static void globalRemove(void*, Proxy*, std::uint32_t) {}
    static inline auto registryListener = listener(&global, &globalRemove);

    static void ping(void*, Proxy* base, std::uint32_t serial) { wl().marshalFlags(base, w::op::wmBasePong, nullptr, wl().getVersion(base), 0, serial); }
    static inline auto wmBaseListener = listener(&ping);

    // --- outputs and scale ----------------------------------------------------
    static void outputGeometry(void*, Proxy*, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, const char*, const char*, std::int32_t) {}
    static void outputMode(void*, Proxy*, std::uint32_t flags, std::int32_t, std::int32_t, std::int32_t refresh) {
        (void)flags; (void)refresh;
    }
    static void outputDone(void* data, Proxy*) { static_cast<State*>(data)->updateScale(); }
    static void outputScale(void* data, Proxy* output, std::int32_t factor) {
        auto& s = *static_cast<State*>(data);
        for (auto& [o, sc] : s.outputs) if (o == output) sc = std::clamp(factor, 1, 8);
    }
    static inline auto outputListener = listener(&outputGeometry, &outputMode, &outputDone, &outputScale);

    static void surfaceEnter(void* data, Proxy*, Proxy* output) {
        auto& s = *static_cast<State*>(data);
        s.enteredOutputs.push_back(output);
        s.updateScale();
    }
    static void surfaceLeave(void* data, Proxy*, Proxy* output) {
        auto& s = *static_cast<State*>(data);
        std::erase(s.enteredOutputs, output);
        s.updateScale();
    }
    static void preferredBufferScale(void* data, Proxy*, std::int32_t factor) {
        auto& s = *static_cast<State*>(data);
        s.preferredScale = std::clamp(factor, 1, 8);
        s.updateScale();
    }
    static void preferredTransform(void*, Proxy*, std::uint32_t) {}
    static inline auto surfaceListener = listener(&surfaceEnter, &surfaceLeave, &preferredBufferScale, &preferredTransform);

    void updateScale() {
        int next = preferredScale;
        if (!next) {
            next = 1;
            for (auto* entered : enteredOutputs)
                for (const auto& [o, sc] : outputs) if (o == entered) next = std::max(next, sc);
        }
        if (next == scale) return;
        scale = next;
        editor.nativeWindowScale = scale;
        editor.cancelInput();
        resizeBuffers();
    }

    // --- xdg surface ----------------------------------------------------------
    static void xdgConfigure(void* data, Proxy* xdg, std::uint32_t serial) {
        auto& s = *static_cast<State*>(data);
        wl().marshalFlags(xdg, w::op::xdgSurfaceAckConfigure, nullptr, wl().getVersion(xdg), 0, serial);
        int nextW = s.pendingWidth > 0 ? s.pendingWidth : s.width, nextH = s.pendingHeight > 0 ? s.pendingHeight : s.height;
        if (s.minWidth) nextW = std::max(nextW, s.minWidth);
        if (s.minHeight) nextH = std::max(nextH, s.minHeight);
        if (s.maxWidth) nextW = std::min(nextW, s.maxWidth);
        if (s.maxHeight) nextH = std::min(nextH, s.maxHeight);
        const bool changed = nextW != s.width || nextH != s.height;
        s.width = std::clamp(nextW, 1, 8192);
        s.height = std::clamp(nextH, 1, 8192);
        if (changed || !s.configured) { s.editor.cancelInput(); s.resizeBuffers(); }
        s.configured = true;
        s.dirty = true;
    }
    static inline auto xdgSurfaceListener = listener(&xdgConfigure);
    static void toplevelConfigure(void* data, Proxy*, std::int32_t width, std::int32_t height, w::Array*) {
        auto& s = *static_cast<State*>(data);
        s.pendingWidth = width;
        s.pendingHeight = height;
    }
    static void toplevelClose(void* data, Proxy*) { static_cast<State*>(data)->closePending = true; }
    static void toplevelBounds(void*, Proxy*, std::int32_t, std::int32_t) {}
    static void toplevelCapabilities(void*, Proxy*, w::Array*) {}
    static inline auto toplevelListener = listener(&toplevelConfigure, &toplevelClose, &toplevelBounds, &toplevelCapabilities);
    static void decorationConfigure(void*, Proxy*, std::uint32_t) {}
    static inline auto decorationListener = listener(&decorationConfigure);

    // --- frames and buffers -----------------------------------------------------
    static void frameDone(void* data, Proxy* callback, std::uint32_t) {
        auto& s = *static_cast<State*>(data);
        if (callback == s.frameCallback) s.frameCallback = nullptr;
        wl().destroy(callback);
        s.frameReady = true;
    }
    static inline auto frameListener = listener(&frameDone);
    static void bufferRelease(void* data, Proxy* buffer) {
        auto& s = *static_cast<State*>(data);
        for (auto& b : s.buffers) if (b.proxy == buffer) b.busy = false;
    }
    static inline auto bufferListener = listener(&bufferRelease);

    void releaseBuffers() {
        for (auto& b : buffers) destroyProxy(b.proxy, w::op::bufferDestroy), b = {};
        if (poolMemory) munmap(poolMemory, poolSize);
        poolMemory = nullptr;
        poolSize = 0;
    }
    void resizeBuffers() {
        const int bw = width * scale, bh = height * scale;
        if (bw < 1 || bh < 1) return;
        surfaceBuffer.resize(bw, bh);
        region.setBounds(bw, bh);
        unpresented.setBounds(bw, bh);
        dirty = true;
        if (bw == bufferWidth && bh == bufferHeight && buffers[0].proxy) return;
        releaseBuffers();
        const std::size_t frame = std::size_t(bw) * std::size_t(bh) * 4;
        const int fd = memfd_create("cell-editor", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, off_t(frame * 2)) != 0) { if (fd >= 0) ::close(fd); return; }
        poolMemory = mmap(nullptr, frame * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (poolMemory == MAP_FAILED) { poolMemory = nullptr; ::close(fd); return; }
        poolSize = frame * 2;
        auto* pool = wl().marshalFlags(shm, w::op::shmCreatePool, wl().shmPool, wl().getVersion(shm), 0, nullptr, fd, std::int32_t(poolSize));
        ::close(fd);
        for (int i = 0; i < 2; ++i) {
            auto& b = buffers[std::size_t(i)];
            b.proxy = wl().marshalFlags(pool, w::op::shmPoolCreateBuffer, wl().buffer, wl().getVersion(pool), 0, nullptr, std::int32_t(frame * std::size_t(i)),
                                        bw, bh, bw * 4, w::shmFormatArgb8888);
            b.pixels = reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(poolMemory) + frame * std::size_t(i));
            listen(b.proxy, bufferListener, this);
        }
        destroyProxy(pool, w::op::shmPoolDestroy);  // buffers keep the memory
        bufferWidth = bw;
        bufferHeight = bh;
    }

    // Paints what changed and commits it. Returns false when it has to wait.
    void frame(bool frameChanged) {
        if (!open || !configured || !visible || !buffers[0].proxy) return;
        const PixelRect whole{0, 0, surfaceBuffer.width(), surfaceBuffer.height()};
        std::array<PixelRect, DirtyRegion::capacity> plan{};
        std::span<const PixelRect> rects;
        if (dirty || frameChanged) { plan[0] = whole; rects = {plan.data(), 1}; }
        else if (!region.empty()) {
            std::array<PixelRect, DirtyRegion::capacity> storage{};
            const auto planned = region.paintPlan(storage);
            std::copy(planned.begin(), planned.end(), plan.begin());
            rects = {plan.data(), planned.size()};
        }
        region.clear();
        dirty = false;
        const FrameClock paintClock;
        DirtyRegion changed;
        changed.setBounds(whole.width, whole.height);
        const auto drawn = layers.paint(surfaceBuffer, editor, scale, rects, changed);
        const double paintMilliseconds = paintClock.elapsedMilliseconds();
        if (!changed.empty()) {
            stats.layerPaints += drawn.layersDrawn;
            if (!drawn.painted) ++stats.layerOnlyFrames;
            for (const auto& r : changed.rects()) unpresented.add(r);
        }
        if (unpresented.empty()) return;
        // Whole frames go into a free buffer, so it is always complete.
        Buffer* target = nullptr;
        for (auto& b : buffers) if (!b.busy) { target = &b; break; }
        if (!target) return;  // both with the compositor: present on a later frame
        const FrameClock presentClock;
        for (int y = 0; y < whole.height; ++y)
            std::memcpy(target->pixels + std::size_t(y) * std::size_t(whole.width),
                        static_cast<const std::byte*>(surfaceBuffer.pixels()) + y * surfaceBuffer.stride(), std::size_t(whole.width) * 4);
        frameCallback = wl().marshalFlags(surface, w::op::surfaceFrame, wl().callback, wl().getVersion(surface), 0, nullptr);
        listen(frameCallback, frameListener, this);
        frameReady = false;
        const auto version = wl().getVersion(surface);
        wl().marshalFlags(surface, w::op::surfaceAttach, nullptr, version, 0, target->proxy, 0, 0);
        if (version >= 3) wl().marshalFlags(surface, w::op::surfaceSetBufferScale, nullptr, version, 0, std::int32_t(scale));
        for (const auto& r : unpresented.rects()) {
            if (version >= 4) wl().marshalFlags(surface, w::op::surfaceDamageBuffer, nullptr, version, 0, r.x, r.y, r.width, r.height);
            else wl().marshalFlags(surface, 2 /* damage, logical */, nullptr, version, 0, r.x / scale, r.y / scale, (r.width + scale - 1) / scale + 1,
                                   (r.height + scale - 1) / scale + 1);
        }
        wl().marshalFlags(surface, w::op::surfaceCommit, nullptr, version, 0);
        target->busy = true;
        recordFrame(stats, !(unpresented.rects().size() == 1 && unpresented.rects()[0] == whole), paintMilliseconds,
                    presentClock.elapsedMilliseconds(), unpresented.rects());
        unpresented.clear();
    }

    // --- input ------------------------------------------------------------
    static void seatCapabilities(void* data, Proxy* seat, std::uint32_t capabilities) {
        auto& s = *static_cast<State*>(data);
        const auto version = wl().getVersion(seat);
        if ((capabilities & 1) && !s.pointer) {
            s.pointer = wl().marshalFlags(seat, w::op::seatGetPointer, wl().pointer, version, 0, nullptr);
            listen(s.pointer, pointerListener, &s);
        }
        if ((capabilities & 2) && !s.keyboard) {
            s.keyboard = wl().marshalFlags(seat, w::op::seatGetKeyboard, wl().keyboard, version, 0, nullptr);
            listen(s.keyboard, keyboardListener, &s);
        }
    }
    static void seatName(void*, Proxy*, const char*) {}
    static inline auto seatListener = listener(&seatCapabilities, &seatName);

    void send(PointerEvent event) {
        event.position = pointerPosition;
        event.fine = shift;
        event.control = control;
        event.alt = alt;
        event.command = super;
        editor.pointer(event);
    }
    void setCursor(int type) {
        if (!pointer || !compositor || !shm) return;
        const auto& c = w::cursors();
        if (!c.loaded()) return;
        if (!cursorTheme) {
            const char* size = std::getenv("XCURSOR_SIZE");
            cursorTheme = c.themeLoad(std::getenv("XCURSOR_THEME"), (size ? std::max(8, std::atoi(size)) : 24) * scale, shm);
            if (!cursorTheme) return;
        }
        static constexpr const char* names[]{"left_ptr", "left_ptr", "watch", "xterm", "crosshair", "crosshair", "hand2", "fleur", "sb_h_double_arrow",
                                             "sb_v_double_arrow"};
        const char* name = type >= 0 && type < 10 ? names[type] : "fleur";
        auto* cursor = c.themeGetCursor(cursorTheme, name);
        if (!cursor) cursor = c.themeGetCursor(cursorTheme, "left_ptr");
        if (!cursor || !cursor->imageCount) return;
        auto* image = cursor->images[0];
        auto* buffer = c.imageGetBuffer(image);
        if (!buffer) return;
        if (!cursorSurface) cursorSurface = wl().marshalFlags(compositor, w::op::compositorCreateSurface, wl().surface, wl().getVersion(compositor), 0, nullptr);
        const auto version = wl().getVersion(cursorSurface);
        wl().marshalFlags(cursorSurface, w::op::surfaceAttach, nullptr, version, 0, buffer, 0, 0);
        if (version >= 3) wl().marshalFlags(cursorSurface, w::op::surfaceSetBufferScale, nullptr, version, 0, std::int32_t(scale));
        if (version >= 4) wl().marshalFlags(cursorSurface, w::op::surfaceDamageBuffer, nullptr, version, 0, 0, 0, std::int32_t(image->width), std::int32_t(image->height));
        wl().marshalFlags(cursorSurface, w::op::surfaceCommit, nullptr, version, 0);
        wl().marshalFlags(pointer, w::op::pointerSetCursor, nullptr, wl().getVersion(pointer), 0, pointerSerial, cursorSurface,
                          std::int32_t(image->hotspotX / std::uint32_t(scale)), std::int32_t(image->hotspotY / std::uint32_t(scale)));
        cursorType = type;
    }
    static void pointerEnter(void* data, Proxy*, std::uint32_t serial, Proxy*, w::Fixed x, w::Fixed y) {
        auto& s = *static_cast<State*>(data);
        s.pointerSerial = serial;
        s.pointerPosition = {w::fromFixed(x), w::fromFixed(y)};
        s.cursorType = -1;
        s.setCursor(s.editor.pointerCursor());
        s.send({PointerAction::move});
    }
    static void pointerLeave(void*, Proxy*, std::uint32_t, Proxy*) {}
    static void pointerMotion(void* data, Proxy*, std::uint32_t, w::Fixed x, w::Fixed y) {
        auto& s = *static_cast<State*>(data);
        s.pointerPosition = {w::fromFixed(x), w::fromFixed(y)};
        s.send({PointerAction::move});
    }
    static void pointerButton(void* data, Proxy*, std::uint32_t, std::uint32_t time, std::uint32_t button, std::uint32_t state) {
        auto& s = *static_cast<State*>(data);
        const bool down = state == 1;
        constexpr std::uint32_t left = 0x110, right = 0x111, middle = 0x112;
        if (button == right) { if (down) s.send({PointerAction::context}); return; }
        if (button != left && button != middle) return;
        const bool repeat = down && time - s.lastClickTime < 300 && std::abs(s.pointerPosition.x - s.lastClick.x) < 5 &&
                            std::abs(s.pointerPosition.y - s.lastClick.y) < 5;
        if (down) { s.lastClickTime = time; s.lastClick = s.pointerPosition; }
        PointerEvent event{down ? PointerAction::down : PointerAction::up, {}, 0, false, repeat};
        event.button = button == middle ? PointerButton::middle : PointerButton::primary;
        s.send(event);
    }
    static void pointerAxis(void* data, Proxy*, std::uint32_t, std::uint32_t axis, w::Fixed value) {
        auto& s = *static_cast<State*>(data);
        if (axis != 0 || value == 0) return;  // vertical scrolling only
        s.send({PointerAction::wheel, {}, value < 0 ? 1. : -1.});
    }
    static void pointerFrame(void*, Proxy*) {}
    static void pointerAxisSource(void*, Proxy*, std::uint32_t) {}
    static void pointerAxisStop(void*, Proxy*, std::uint32_t, std::uint32_t) {}
    static void pointerAxisDiscrete(void*, Proxy*, std::uint32_t, std::int32_t) {}
    static inline auto pointerListener = listener(&pointerEnter, &pointerLeave, &pointerMotion, &pointerButton, &pointerAxis, &pointerFrame,
                                                  &pointerAxisSource, &pointerAxisStop, &pointerAxisDiscrete);

    static void keymap(void* data, Proxy*, std::uint32_t format, std::int32_t fd, std::uint32_t size) {
        auto& s = *static_cast<State*>(data);
        const auto& x = w::xkb();
        if (format == 1 && x.loaded() && size > 0) {
            void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (map != MAP_FAILED) {
                if (!s.xkbContext) s.xkbContext = x.contextNew(0);
                // The map is NUL-terminated by the protocol.
                void* next = s.xkbContext ? x.keymapNewFromString(s.xkbContext, static_cast<const char*>(map), 1, 0) : nullptr;
                munmap(map, size);
                if (next) {
                    if (s.xkbState) x.stateUnref(s.xkbState);
                    if (s.xkbKeymap) x.keymapUnref(s.xkbKeymap);
                    s.xkbKeymap = next;
                    s.xkbState = x.stateNew(next);
                }
            }
        }
        ::close(fd);
    }
    static void keyboardEnter(void*, Proxy*, std::uint32_t, Proxy*, w::Array*) {}
    static void keyboardLeave(void* data, Proxy*, std::uint32_t, Proxy*) {
        auto& s = *static_cast<State*>(data);
        s.repeatKey = 0;
        s.shift = s.control = s.alt = s.super = false;
    }
    void deliverKey(std::uint32_t evdev, bool down, bool repeat) {
        const auto& x = w::xkb();
        std::uint32_t sym = 0;
        char32_t text = 0;
        if (xkbState) {
            sym = x.stateKeyGetOneSym(xkbState, evdev + 8);
            const auto u = x.stateKeyGetUtf32(xkbState, evdev + 8);
            text = u >= 32 && u != 127 ? char32_t(u) : 0;
        } else {
            sym = fallbackSym(evdev, shift);
            text = sym >= 32 && sym < 127 ? char32_t(sym) : 0;
        }
        if (!sym) return;
        const int code = cellKey(sym, shift);
        const KeyEvent event{code, shift, control, alt, super, repeat, control || super ? char32_t(0) : text};
        if (down) editor.keyboard(event);
        else editor.keyReleased(event);
    }
    static void key(void* data, Proxy*, std::uint32_t, std::uint32_t, std::uint32_t evdev, std::uint32_t state) {
        auto& s = *static_cast<State*>(data);
        const bool down = state == 1;
        s.deliverKey(evdev, down, false);
        const auto& x = w::xkb();
        const bool repeats = s.xkbKeymap && x.keymapKeyRepeats ? x.keymapKeyRepeats(s.xkbKeymap, evdev + 8) != 0 : evdev != 42 && evdev != 54 && evdev != 29;
        if (down && repeats && s.repeatRate > 0) {
            s.repeatKey = evdev;
            s.nextRepeat = std::chrono::steady_clock::now() + std::chrono::milliseconds(s.repeatDelay);
        } else if (!down && s.repeatKey == evdev) s.repeatKey = 0;
    }
    static void modifiers(void* data, Proxy*, std::uint32_t, std::uint32_t depressed, std::uint32_t latched, std::uint32_t locked, std::uint32_t group) {
        auto& s = *static_cast<State*>(data);
        const auto& x = w::xkb();
        if (s.xkbState) {
            x.stateUpdateMask(s.xkbState, depressed, latched, locked, 0, 0, group);
            constexpr int effective = 8;  // XKB_STATE_MODS_EFFECTIVE
            s.shift = x.stateModNameIsActive(s.xkbState, "Shift", effective) > 0;
            s.control = x.stateModNameIsActive(s.xkbState, "Control", effective) > 0;
            s.alt = x.stateModNameIsActive(s.xkbState, "Mod1", effective) > 0;
            s.super = x.stateModNameIsActive(s.xkbState, "Mod4", effective) > 0;
        } else {
            const auto mods = depressed | latched;
            s.shift = mods & 1; s.control = mods & 4; s.alt = mods & 8; s.super = mods & 64;
        }
    }
    static void repeatInfo(void* data, Proxy*, std::int32_t rate, std::int32_t delay) {
        auto& s = *static_cast<State*>(data);
        s.repeatRate = std::max(0, rate);
        s.repeatDelay = std::max(0, delay);
    }
    static inline auto keyboardListener = listener(&keymap, &keyboardEnter, &keyboardLeave, &key, &modifiers, &repeatInfo);

    void repeatKeys() {
        if (!repeatKey || repeatRate <= 0) return;
        const auto now = std::chrono::steady_clock::now();
        for (int i = 0; i < 4 && repeatKey && now >= nextRepeat; ++i) {
            deliverKey(repeatKey, true, true);
            nextRepeat += std::chrono::microseconds(1000000 / repeatRate);
        }
        if (now >= nextRepeat) nextRepeat = now;  // fell behind: do not burst
    }

    // --- connection -------------------------------------------------------
    void pump() {
        auto& c = wl();
        while (c.prepareRead(display) != 0) c.dispatchPending(display);
        c.flush(display);
        pollfd p{c.getFd(display), POLLIN, 0};
        if (::poll(&p, 1, 0) > 0) c.readEvents(display);
        else c.cancelRead(display);
        c.dispatchPending(display);
        c.flush(display);
    }

    void destroyAll() {
        const auto& x = w::xkb();
        if (xkbState) x.stateUnref(xkbState);
        if (xkbKeymap) x.keymapUnref(xkbKeymap);
        if (xkbContext && x.contextUnref) x.contextUnref(xkbContext);
        xkbState = xkbKeymap = xkbContext = nullptr;
        if (!display) return;
        releaseBuffers();
        bufferWidth = bufferHeight = 0;
        destroyProxy(frameCallback);
        destroyProxy(decoration, w::op::decorationDestroy);
        destroyProxy(toplevel, w::op::toplevelDestroy);
        destroyProxy(xdgSurface, w::op::xdgSurfaceDestroy);
        destroyProxy(surface, w::op::surfaceDestroy);
        destroyProxy(cursorSurface, w::op::surfaceDestroy);
        if (cursorTheme && w::cursors().themeDestroy) w::cursors().themeDestroy(cursorTheme);
        cursorTheme = nullptr;
        destroyProxy(pointer, wl().getVersion(pointer) >= 3 ? w::op::pointerRelease : ~0u);
        destroyProxy(keyboard, wl().getVersion(keyboard) >= 3 ? w::op::keyboardRelease : ~0u);
        destroyProxy(seat, wl().getVersion(seat) >= 5 ? w::op::seatRelease : ~0u);
        for (auto& [o, sc] : outputs) destroyProxy(o);
        outputs.clear();
        enteredOutputs.clear();
        destroyProxy(decorations, 0);
        destroyProxy(wmBase, w::op::wmBaseDestroy);
        destroyProxy(shm);
        destroyProxy(compositor);
        destroyProxy(registry);
        wl().flush(display);
        wl().disconnect(display);
        display = nullptr;
    }
};

bool WaylandWindow::preferred() {
    if (const char* forced = std::getenv("CELL_UI_BACKEND")) {
        if (std::strcmp(forced, "wayland") == 0) return w::client().loaded();
        if (std::strcmp(forced, "x11") == 0) return false;
    }
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const char* x11 = std::getenv("DISPLAY");
    return wayland && *wayland && !(x11 && *x11) && w::client().loaded();
}

WaylandWindow::WaylandWindow(Editor& editor) : state_(std::make_unique<State>(editor)) {}
WaylandWindow::~WaylandWindow() { close(); }

bool WaylandWindow::open(int width, int height, std::string& error) {
    auto& s = *state_;
    if (s.open) return false;
    if (!wl().loaded()) { error = "libwayland-client 1.20 or later is not available"; return false; }
    s.display = wl().connect(nullptr);
    if (!s.display) { error = "no Wayland compositor"; return false; }
    s.registry = wl().marshalFlags(reinterpret_cast<Proxy*>(s.display), w::op::displayGetRegistry, wl().registry, 1, 0, nullptr);
    listen(s.registry, State::registryListener, &s);
    wl().roundtrip(s.display);
    wl().roundtrip(s.display);  // outputs and seat capabilities
    if (!s.compositor || !s.shm || !s.wmBase) {
        error = "the compositor lacks wl_compositor, wl_shm or xdg_wm_base";
        s.destroyAll();
        return false;
    }
    s.width = std::clamp(width, 1, 8192);
    s.height = std::clamp(height, 1, 8192);
    s.surface = wl().marshalFlags(s.compositor, w::op::compositorCreateSurface, wl().surface, wl().getVersion(s.compositor), 0, nullptr);
    listen(s.surface, State::surfaceListener, &s);
    s.xdgSurface = wl().marshalFlags(s.wmBase, w::op::wmBaseGetXdgSurface, &w::xdgSurface, wl().getVersion(s.wmBase), 0, nullptr, s.surface);
    listen(s.xdgSurface, State::xdgSurfaceListener, &s);
    s.toplevel = wl().marshalFlags(s.xdgSurface, w::op::xdgSurfaceGetToplevel, &w::xdgToplevel, wl().getVersion(s.xdgSurface), 0, nullptr);
    listen(s.toplevel, State::toplevelListener, &s);
    const auto version = wl().getVersion(s.toplevel);
    wl().marshalFlags(s.toplevel, w::op::toplevelSetTitle, nullptr, version, 0, s.editor.title());
    wl().marshalFlags(s.toplevel, w::op::toplevelSetAppId, nullptr, version, 0, "org.cell.editor");
    if (s.minWidth || s.minHeight) wl().marshalFlags(s.toplevel, w::op::toplevelSetMinSize, nullptr, version, 0, s.minWidth, s.minHeight);
    if (s.maxWidth || s.maxHeight) wl().marshalFlags(s.toplevel, w::op::toplevelSetMaxSize, nullptr, version, 0, s.maxWidth, s.maxHeight);
    if (s.decorations) {
        s.decoration = wl().marshalFlags(s.decorations, w::op::decorationManagerGetToplevelDecoration, &w::toplevelDecoration, 1, 0, nullptr, s.toplevel);
        listen(s.decoration, State::decorationListener, &s);
        wl().marshalFlags(s.decoration, w::op::decorationSetMode, nullptr, 1, 0, std::uint32_t(2));  // server-side
    }
    wl().marshalFlags(s.surface, w::op::surfaceCommit, nullptr, wl().getVersion(s.surface), 0);
    for (int i = 0; i < 8 && !s.configured; ++i) if (wl().roundtrip(s.display) < 0) break;
    if (!s.configured) { error = "the compositor did not configure the window"; s.destroyAll(); return false; }
    s.open = true;
    s.editor.nativeWindowHandle = reinterpret_cast<std::uintptr_t>(s.surface);
    s.editor.nativeWindowScale = s.scale;
    s.editor.invalidate = [st = state_.get()] { st->dirty = true; };
    s.editor.invalidateArea = [st = state_.get()](Rect area) { st->region.add(devicePixels(area, st->scale, st->surfaceBuffer.width(), st->surfaceBuffer.height())); };
    s.stats.backend = "Wayland shared memory";
    s.stats.gpu = false;
    s.pacing.record(s.stats);
    s.systemSettings.forget();
    s.systemSettings.refresh(s.editor);
    return true;
}

void WaylandWindow::close() {
    auto& s = *state_;
    if (!s.open && !s.display) return;
    if (s.open) {
        s.editor.invalidate = {};
        s.editor.invalidateArea = {};
        s.editor.nativeWindowHandle = 0;
        if (s.visible) s.editor.visibility(false);
    }
    s.open = s.visible = s.configured = false;
    s.destroyAll();
}

void WaylandWindow::show(bool visible) {
    auto& s = *state_;
    if (!s.open || visible == s.visible) return;
    s.visible = visible;
    s.editor.visibility(visible);
    if (!visible) {
        // Unmap: a null buffer hides the surface until the next commit with one.
        wl().marshalFlags(s.surface, w::op::surfaceAttach, nullptr, wl().getVersion(s.surface), 0, nullptr, 0, 0);
        wl().marshalFlags(s.surface, w::op::surfaceCommit, nullptr, wl().getVersion(s.surface), 0);
        s.configured = false;
        wl().flush(s.display);
    } else {
        if (!s.configured) {
            wl().marshalFlags(s.surface, w::op::surfaceCommit, nullptr, wl().getVersion(s.surface), 0);
            for (int i = 0; i < 8 && !s.configured; ++i) if (wl().roundtrip(s.display) < 0) break;
        }
        s.dirty = true;
        s.frameReady = true;
    }
}

bool WaylandWindow::resize(int width, int height) {
    auto& s = *state_;
    if (!s.open || width < 1 || height < 1 || width > 8192 || height > 8192) return false;
    // A floating window may pick its size; the compositor's next configure wins.
    s.width = width;
    s.height = height;
    s.resizeBuffers();
    return true;
}

void WaylandWindow::setSizeLimits(int minWidth, int minHeight, int maxWidth, int maxHeight) {
    auto& s = *state_;
    s.minWidth = std::max(0, minWidth);
    s.minHeight = std::max(0, minHeight);
    s.maxWidth = std::max(0, maxWidth);
    s.maxHeight = std::max(0, maxHeight);
    if (!s.toplevel) return;
    const auto version = wl().getVersion(s.toplevel);
    wl().marshalFlags(s.toplevel, w::op::toplevelSetMinSize, nullptr, version, 0, s.minWidth, s.minHeight);
    wl().marshalFlags(s.toplevel, w::op::toplevelSetMaxSize, nullptr, version, 0, s.maxWidth, s.maxHeight);
}

void WaylandWindow::poll() {
    auto& s = *state_;
    if (!s.display) return;
    s.pump();
    if (wl().getError(s.display) != 0) {
        // A protocol error or a lost connection ends the window.
        s.closePending = true;
    }
    if (s.closePending) {
        close();
        return;
    }
    if (!s.open || !s.visible) return;
    s.repeatKeys();
    if (s.editor.pointerCursor() != s.cursorType && s.pointer) s.setCursor(s.editor.pointerCursor());
    // Frames follow the compositor's frame callbacks and the frame rate limit.
    if (s.frameReady && s.pacing.due(std::chrono::steady_clock::now())) {
        const bool changed = s.editor.advanceFrame();
        if (s.open && (s.dirty || changed || !s.region.empty() || s.editor.layersPending() || !s.unpresented.empty())) s.frame(changed);
    }
    s.editor.takeAnnouncements();  // no screen-reader bridge on Wayland yet
    wl().flush(s.display);
}

bool WaylandWindow::isOpen() const noexcept { return state_->open; }
std::uintptr_t WaylandWindow::nativeHandle() const noexcept { return reinterpret_cast<std::uintptr_t>(state_->surface); }
double WaylandWindow::contentScale() const noexcept { return state_->scale; }
WindowPresentationStats WaylandWindow::presentationStats() const { return state_->stats; }
void WaylandWindow::setFrameRateLimit(double rate) {
    state_->pacing.limit = std::isfinite(rate) && rate >= 0 ? rate : 60;
    state_->pacing.record(state_->stats);
}
int WaylandWindow::frameInterval() const { return state_->pacing.intervalMilliseconds(); }

} // namespace cell::ui::detail
