# REAPER JSFX Session Link bridge

Use this bridge to send a stereo peak or a macro from JSFX to a CELL
plug-in, or to send a CELL control value back to JSFX. Both directions
carry a normalized value from 0 to 1. The Lua relay runs on REAPER's
control thread at up to 30 Hz. JSFX reads and writes a single packed
value per block through REAPER's named `gmem` buffer. The native bridge
uses the same local Session Links as other CELL plug-ins.

## Build and install

```sh
cmake -S framework -B build-reaper -DCELL_SDK_REAPER_SESSION_LINK=ON
cmake --build build-reaper --config Release --target reaper_cell_session_link
```

An installed SDK can also build the example directory
`share/cell/examples/reaper_session_link` using `CMAKE_PREFIX_PATH` to find
Cell. Build for the same CPU architecture as REAPER.

1. Copy the built `reaper_cell_session_link` module into the REAPER resource
   path's `UserPlugins` directory and restart REAPER.
2. Copy the two `.jsfx` files from `examples/reaper_session_link` to
   `Effects` and rescan. Load `Cell Session Link.lua` as a ReaScript in
   the Action List.
3. Add **Cell Session Send**, **Cell Session Receive**, or both to tracks
   in the project. Set their link slot to the same number you enter in
   the relay. Run the action and choose which directions to enable.
4. For JSFX to CELL, copy the publisher token from the ReaScript console
   into the receiving plug-in's Session Link control. For CELL to JSFX,
   paste the native publisher's token into the relay dialog.

Choose one sender and one relay per slot. Use distinct slots for
different links, including across open REAPER projects. The relay reserves
its slot for its lifetime and exits when the active project changes.
The receiver ramps back to unity when an incoming link expires.
JSFX sends updates while REAPER processes the track. For CELL to JSFX,
publish periodically even when the value holds steady so the relay can
distinguish a held value from a disconnected sender.

## Integrate a CELL plug-in

Use `<cell/session_scalar.hpp>` with the usual Session Link endpoints.
On the control thread, open or attach the endpoint and arrange its
lifetime as described in the [Session Links guide](SESSION-LINKS.md).
In an audio callback, use `cell::session::publishScalar(publisher, value)`
or call `subscriber.read(message)` and pass an updated message to
`cell::session::decodeScalar(message)`. The schema is `CSL1`, a single
32-bit float in the range 0 to 1. Handle stale incoming values using a
timeout and the plug-in's local default.

Use this bridge for meters, macros and other control-rate interaction.
Use REAPER's track sends, sidechains, or MIDI routing for sample-aligned
audio and events.

The extension exposes a small Lua API that ReaScripts can also call
directly. `CELL_JSFX_Open("")` creates a publisher and
`CELL_JSFX_Open(token)` connects a subscriber. Both return 0 on failure.
Use `CELL_JSFX_Token(handle)`, `CELL_JSFX_Send(handle, value)`, and
`CELL_JSFX_Receive(handle)` to exchange values. Receive returns −1
while waiting for a new value or −2 when closed. Use
`CELL_JSFX_Close(handle)` when the script exits.

[REAPER JSFX programming reference](https://www.reaper.fm/sdk/js/js.php)
