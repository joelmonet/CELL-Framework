# Wayland

Linux editor windows that have no parent can be native Wayland windows using
xdg-shell. That covers standalone apps and floating editors. Editors embedded
in a host's window keep using X11 (XWayland on Wayland desktops), because
Wayland has no way to embed one application's surface in another's.

| Situation | Backend |
| --- | --- |
| `Window::open(parent)` with a parent | X11 |
| no parent, `CELL_UI_BACKEND=wayland` | Wayland |
| no parent, `CELL_UI_BACKEND=x11` | X11 |
| no parent, `WAYLAND_DISPLAY` set and `DISPLAY` not set | Wayland |
| no parent, both set | X11 (the mature path) |

If the Wayland window cannot open, `open()` falls back to X11 and records
the reason in `presentationStats().fallbackReason`. Examples: no
compositor, or a compositor without `xdg_wm_base`.

Libraries are opened at run time, so building needs no Wayland packages:
- `libwayland-client` 1.20 or later (required).
- `libwayland-cursor` (pointer cursors).
- `libxkbcommon` (keymaps). Without it a built-in US layout is used.

The xdg-shell and xdg-decoration interface tables are declared in
`src/ui/wayland_runtime.cpp`, written from the published protocol
descriptions.

## What works
- **Drawing:** the same Surface and layer compositor as X11. Frames are
  copied into shared-memory buffers (two in flight) and committed with
  damage for each changed rectangle. A layer refresh damages only the layer.
- **Frame pacing:** frames wait for the compositor's frame callbacks, so a
  hidden or covered window draws nothing. They also follow
  `setFrameRateLimit`.
- **Size and scale:**
  - The compositor's configure sets the size, within `setSizeLimits`.
  - The buffer scale is the largest scale of the outputs the window is on,
    or `preferred_buffer_scale` on wl_compositor version 6.
  - `Editor::nativeWindowScale` follows the scale, and pointer coordinates
    are already logical.
- **Input:**
  - Pointer motion, primary, middle and context buttons, double click and
    the vertical wheel.
  - Keyboard through the compositor's xkb keymap: Cell key codes as on X11,
    text from the keymap, Shift, Control, Alt and Super.
  - Client-side key repeat at the compositor's rate and delay.
- **Cursors:** set from `Editor::pointerCursor()` through the cursor theme
  (`XCURSOR_THEME`, `XCURSOR_SIZE`).
- **Decorations:** server-side decorations are requested where
  `zxdg_decoration_manager_v1` exists (KDE, wlroots compositors). See the
  limits below for GNOME.
- **Close and system settings:** `xdg_toplevel.close` closes the window, as
  the window manager's close does on X11. OS accessibility settings come
  from the desktop portal, as on X11.

## Not yet
- **Decorations on GNOME:** Mutter does not offer server-side decorations,
  so the window has no title bar there. Drawing them would need libdecor
  (present on most systems) or decorations drawn by Cell.
- **Fractional scaling** (`wp_fractional_scale_v1` with `wp_viewporter`). A
  150 % output currently gets a 2x buffer, which the compositor scales down.
- **GPU presentation (EGL) and the GPU canvas.** Wayland windows present
  from shared memory.
- **Other features:** clipboard, drag and drop, text input methods,
  touch, and horizontal scrolling.
- **Screen readers:** AT-SPI works over D-Bus on Wayland, but there is no
  bridge for these windows yet. `announce` messages are dropped.

## Validation
`cell_wayland_window` runs a small compositor in the test process. It is
built on `libwayland-server`, has an xkbcommon US keymap, and talks real wire
protocol to the window. The test covers:
- First configure and title.
- Committed frames that are pixel-identical to a Blend2D render.
- Damage that is only the layer rectangle.
- No commits while frame callbacks are withheld.
- Resizing by configure.
- A scale-2 output producing a 2x buffer.
- Pointer events in logical coordinates, including double click, wheel
  and context.
- Keys, shift and Cell key codes.
- Key repeat timing.
- The compositor's close request.

None of this has been tried yet on GNOME, KDE or Sway.
