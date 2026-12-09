// Original Cell Framework implementation; see LICENSE.
#pragma once
// Wayland client support loaded at run time: libwayland-client (required),
// libwayland-cursor and libxkbcommon (optional). No development packages are
// needed to build. Structure layouts are libwayland's stable ABI; the
// xdg-shell and xdg-decoration interface tables are written here from the
// published protocol descriptions, as wayland-scanner would generate them.
#include <cstddef>
#include <cstdint>

namespace cell::ui::detail::wayland {

struct Message {
    const char* name;
    const char* signature;
    const struct Interface** types;
};
struct Interface {
    const char* name;
    int version;
    int methodCount;
    const Message* methods;
    int eventCount;
    const Message* events;
};
struct Array { std::size_t size, alloc; void* data; };
using Fixed = std::int32_t;  // 24.8 fixed point
inline double fromFixed(Fixed f) noexcept { return f / 256.0; }
struct Proxy;
struct Display;

// libwayland-client.
struct Client {
    void* library{};
    Display* (*connect)(const char*){};
    void (*disconnect)(Display*){};
    int (*getFd)(Display*){};
    int (*dispatchPending)(Display*){};
    int (*prepareRead)(Display*){};
    int (*readEvents)(Display*){};
    void (*cancelRead)(Display*){};
    int (*flush)(Display*){};
    int (*roundtrip)(Display*){};
    int (*getError)(Display*){};
    Proxy* (*marshalFlags)(Proxy*, std::uint32_t opcode, const Interface*, std::uint32_t version, std::uint32_t flags, ...){};
    int (*addListener)(Proxy*, void (**)(void), void*){};
    void (*destroy)(Proxy*){};
    std::uint32_t (*getVersion)(Proxy*){};
    const Interface* compositor{};
    const Interface* registry{};
    const Interface* surface{};
    const Interface* region{};
    const Interface* callback{};
    const Interface* shm{};
    const Interface* shmPool{};
    const Interface* buffer{};
    const Interface* seat{};
    const Interface* pointer{};
    const Interface* keyboard{};
    const Interface* output{};
    bool loaded() const noexcept { return library && marshalFlags && compositor; }
};
const Client& client();

// libwayland-cursor (optional).
struct CursorImage { std::uint32_t width, height, hotspotX, hotspotY, delay; };
struct Cursor { unsigned imageCount; CursorImage** images; char* name; };
struct CursorLibrary {
    void* library{};
    void* (*themeLoad)(const char*, int, Proxy* shm){};
    void (*themeDestroy)(void*){};
    Cursor* (*themeGetCursor)(void*, const char*){};
    Proxy* (*imageGetBuffer)(CursorImage*){};
    bool loaded() const noexcept { return themeLoad && themeGetCursor && imageGetBuffer; }
};
const CursorLibrary& cursors();

// libxkbcommon (optional): keymaps, key symbols and text.
struct Xkb {
    void* library{};
    void* (*contextNew)(int){};
    void (*contextUnref)(void*){};
    void* (*keymapNewFromString)(void*, const char*, int format, int flags){};
    void (*keymapUnref)(void*){};
    void* (*stateNew)(void*){};
    void (*stateUnref)(void*){};
    int (*stateUpdateMask)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t){};
    std::uint32_t (*stateKeyGetOneSym)(void*, std::uint32_t){};
    std::uint32_t (*stateKeyGetUtf32)(void*, std::uint32_t){};
    int (*stateModNameIsActive)(void*, const char*, int type){};
    int (*keymapKeyRepeats)(void*, std::uint32_t){};
    bool loaded() const noexcept {
        return contextNew && keymapNewFromString && stateNew && stateUpdateMask && stateKeyGetOneSym && stateKeyGetUtf32 && stateModNameIsActive;
    }
};
const Xkb& xkb();

// xdg-shell (stable) and xdg-decoration (unstable v1).
extern const Interface xdgWmBase, xdgPositioner, xdgSurface, xdgToplevel, xdgPopup;
extern const Interface decorationManager, toplevelDecoration;

// Opcodes used by Cell, from the protocol descriptions.
namespace op {
inline constexpr std::uint32_t displaySync = 0, displayGetRegistry = 1, registryBind = 0;
inline constexpr std::uint32_t compositorCreateSurface = 0;
inline constexpr std::uint32_t surfaceDestroy = 0, surfaceAttach = 1, surfaceFrame = 3, surfaceCommit = 6, surfaceSetBufferScale = 8,
                               surfaceDamageBuffer = 9;
inline constexpr std::uint32_t shmCreatePool = 0, shmPoolCreateBuffer = 0, shmPoolDestroy = 1, bufferDestroy = 0;
inline constexpr std::uint32_t seatGetPointer = 0, seatGetKeyboard = 1, seatRelease = 3;
inline constexpr std::uint32_t pointerSetCursor = 0, pointerRelease = 1, keyboardRelease = 0, outputRelease = 0;
inline constexpr std::uint32_t wmBaseDestroy = 0, wmBaseGetXdgSurface = 2, wmBasePong = 3;
inline constexpr std::uint32_t xdgSurfaceDestroy = 0, xdgSurfaceGetToplevel = 1, xdgSurfaceAckConfigure = 4;
inline constexpr std::uint32_t toplevelDestroy = 0, toplevelSetTitle = 2, toplevelSetAppId = 3, toplevelSetMaxSize = 7, toplevelSetMinSize = 8;
inline constexpr std::uint32_t decorationManagerGetToplevelDecoration = 1, decorationDestroy = 0, decorationSetMode = 1;
}
inline constexpr std::uint32_t marshalDestroy = 1;  // WL_MARSHAL_FLAG_DESTROY
inline constexpr std::uint32_t shmFormatArgb8888 = 0;

} // namespace cell::ui::detail::wayland
