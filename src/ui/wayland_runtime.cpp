// Original Cell Framework implementation; see LICENSE.
#include "wayland_runtime.hpp"
#include <dlfcn.h>
#include <type_traits>

namespace cell::ui::detail::wayland {
namespace {
template <class F> void load(void* library, F& target, const char* name) {
    target = library ? reinterpret_cast<F>(dlsym(library, name)) : nullptr;
}
const Interface* interfaceSymbol(void* library, const char* name) {
    return library ? static_cast<const Interface*>(dlsym(library, name)) : nullptr;
}
void linkCoreTypes(const Client&);
} // namespace

const Client& client() {
    static const Client value = [] {
        Client c;
        c.library = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!c.library) return c;
        load(c.library, c.connect, "wl_display_connect");
        load(c.library, c.disconnect, "wl_display_disconnect");
        load(c.library, c.getFd, "wl_display_get_fd");
        load(c.library, c.dispatchPending, "wl_display_dispatch_pending");
        load(c.library, c.prepareRead, "wl_display_prepare_read");
        load(c.library, c.readEvents, "wl_display_read_events");
        load(c.library, c.cancelRead, "wl_display_cancel_read");
        load(c.library, c.flush, "wl_display_flush");
        load(c.library, c.roundtrip, "wl_display_roundtrip");
        load(c.library, c.getError, "wl_display_get_error");
        load(c.library, c.marshalFlags, "wl_proxy_marshal_flags");  // libwayland 1.20+
        load(c.library, c.addListener, "wl_proxy_add_listener");
        load(c.library, c.destroy, "wl_proxy_destroy");
        load(c.library, c.getVersion, "wl_proxy_get_version");
        c.compositor = interfaceSymbol(c.library, "wl_compositor_interface");
        c.registry = interfaceSymbol(c.library, "wl_registry_interface");
        c.surface = interfaceSymbol(c.library, "wl_surface_interface");
        c.region = interfaceSymbol(c.library, "wl_region_interface");
        c.callback = interfaceSymbol(c.library, "wl_callback_interface");
        c.shm = interfaceSymbol(c.library, "wl_shm_interface");
        c.shmPool = interfaceSymbol(c.library, "wl_shm_pool_interface");
        c.buffer = interfaceSymbol(c.library, "wl_buffer_interface");
        c.seat = interfaceSymbol(c.library, "wl_seat_interface");
        c.pointer = interfaceSymbol(c.library, "wl_pointer_interface");
        c.keyboard = interfaceSymbol(c.library, "wl_keyboard_interface");
        c.output = interfaceSymbol(c.library, "wl_output_interface");
        linkCoreTypes(c);
        return c;
    }();
    return value;
}

const CursorLibrary& cursors() {
    static const CursorLibrary value = [] {
        CursorLibrary c;
        c.library = dlopen("libwayland-cursor.so.0", RTLD_NOW | RTLD_LOCAL);
        load(c.library, c.themeLoad, "wl_cursor_theme_load");
        load(c.library, c.themeDestroy, "wl_cursor_theme_destroy");
        load(c.library, c.themeGetCursor, "wl_cursor_theme_get_cursor");
        load(c.library, c.imageGetBuffer, "wl_cursor_image_get_buffer");
        return c;
    }();
    return value;
}

const Xkb& xkb() {
    static const Xkb value = [] {
        Xkb x;
        x.library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
        load(x.library, x.contextNew, "xkb_context_new");
        load(x.library, x.contextUnref, "xkb_context_unref");
        load(x.library, x.keymapNewFromString, "xkb_keymap_new_from_string");
        load(x.library, x.keymapUnref, "xkb_keymap_unref");
        load(x.library, x.stateNew, "xkb_state_new");
        load(x.library, x.stateUnref, "xkb_state_unref");
        load(x.library, x.stateUpdateMask, "xkb_state_update_mask");
        load(x.library, x.stateKeyGetOneSym, "xkb_state_key_get_one_sym");
        load(x.library, x.stateKeyGetUtf32, "xkb_state_key_get_utf32");
        load(x.library, x.stateModNameIsActive, "xkb_state_mod_name_is_active");
        load(x.library, x.keymapKeyRepeats, "xkb_keymap_key_repeats");
        return x;
    }();
    return value;
}

// --- xdg-shell -------------------------------------------------------------
// Types arrays list, per argument, the interface of object and new_id
// arguments (null for other arguments). The core interfaces they refer to
// are libwayland's; they are filled in once, when the tables are first used.
namespace {
const Interface* none[8]{};
const Interface* getXdgSurfaceTypes[]{&xdgSurface, nullptr};
const Interface* createPositionerTypes[]{&xdgPositioner};
const Interface* getToplevelTypes[]{&xdgToplevel};
const Interface* getPopupTypes[]{&xdgPopup, &xdgSurface, &xdgPositioner};
const Interface* setParentTypes[]{&xdgToplevel};
const Interface* seatSerialTypes[]{nullptr, nullptr, nullptr, nullptr};  // [0] = wl_seat
const Interface* outputTypes[]{nullptr};                                 // wl_output
const Interface* popupGrabTypes[]{nullptr, nullptr};                     // wl_seat, serial
const Interface* positionerParentTypes[]{&xdgPositioner, nullptr};
const Interface* getDecorationTypes[]{&toplevelDecoration, &xdgToplevel};

const Message wmBaseRequests[]{
    {"destroy", "", none}, {"create_positioner", "n", createPositionerTypes}, {"get_xdg_surface", "no", getXdgSurfaceTypes}, {"pong", "u", none}};
const Message wmBaseEvents[]{{"ping", "u", none}};
const Message positionerRequests[]{
    {"destroy", "", none}, {"set_size", "ii", none}, {"set_anchor_rect", "iiii", none}, {"set_anchor", "u", none},
    {"set_gravity", "u", none}, {"set_constraint_adjustment", "u", none}, {"set_offset", "ii", none},
    {"set_reactive", "3", none}, {"set_parent_size", "3ii", none}, {"set_parent_configure", "3u", none}};
const Message xdgSurfaceRequests[]{
    {"destroy", "", none}, {"get_toplevel", "n", getToplevelTypes}, {"get_popup", "n?oo", getPopupTypes},
    {"set_window_geometry", "iiii", none}, {"ack_configure", "u", none}};
const Message xdgSurfaceEvents[]{{"configure", "u", none}};
const Message toplevelRequests[]{
    {"destroy", "", none}, {"set_parent", "?o", setParentTypes}, {"set_title", "s", none}, {"set_app_id", "s", none},
    {"show_window_menu", "ouii", seatSerialTypes}, {"move", "ou", seatSerialTypes}, {"resize", "ouu", seatSerialTypes},
    {"set_max_size", "ii", none}, {"set_min_size", "ii", none}, {"set_maximized", "", none}, {"unset_maximized", "", none},
    {"set_fullscreen", "?o", outputTypes}, {"unset_fullscreen", "", none}, {"set_minimized", "", none}};
const Message toplevelEvents[]{
    {"configure", "iia", none}, {"close", "", none}, {"configure_bounds", "4ii", none}, {"wm_capabilities", "5a", none}};
const Message popupRequests[]{{"destroy", "", none}, {"grab", "ou", popupGrabTypes}, {"reposition", "3ou", positionerParentTypes}};
const Message popupEvents[]{{"configure", "iiii", none}, {"popup_done", "", none}, {"repositioned", "3u", none}};
const Message decorationManagerRequests[]{{"destroy", "", none}, {"get_toplevel_decoration", "no", getDecorationTypes}};
const Message decorationRequests[]{{"destroy", "", none}, {"set_mode", "u", none}, {"unset_mode", "", none}};
const Message decorationEvents[]{{"configure", "u", none}};

// Points the object arguments that refer to core interfaces at libwayland's
// interface definitions (called once, when libwayland-client is loaded).
void linkCoreTypes(const Client& c) {
    seatSerialTypes[0] = c.seat;
    outputTypes[0] = c.output;
    popupGrabTypes[0] = c.seat;
    getXdgSurfaceTypes[1] = c.surface;
}
} // namespace

const Interface xdgWmBase{"xdg_wm_base", 6, 4, wmBaseRequests, 1, wmBaseEvents};
const Interface xdgPositioner{"xdg_positioner", 6, 10, positionerRequests, 0, nullptr};
const Interface xdgSurface{"xdg_surface", 6, 5, xdgSurfaceRequests, 1, xdgSurfaceEvents};
const Interface xdgToplevel{"xdg_toplevel", 6, 14, toplevelRequests, 4, toplevelEvents};
const Interface xdgPopup{"xdg_popup", 6, 3, popupRequests, 3, popupEvents};
const Interface decorationManager{"zxdg_decoration_manager_v1", 1, 2, decorationManagerRequests, 0, nullptr};
const Interface toplevelDecoration{"zxdg_toplevel_decoration_v1", 1, 3, decorationRequests, 1, decorationEvents};

} // namespace cell::ui::detail::wayland
