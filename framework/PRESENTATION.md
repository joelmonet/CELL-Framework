# Native window presentation

Cell's Canvas draws every editor with Blend2D into a `Surface`. Presentation
is the step after that: getting changed pixels from the Surface onto the
screen. Native windows (`cell::ui::Window`) use the platform's GPU for it
and fall back to the system's software path automatically.

| Platform | GPU presenter | Software fallback |
| --- | --- | --- |
| Windows 8+ | Direct3D 11, flip-model DXGI swap chain | GDI |
| macOS | Metal (`CAMetalLayer`) | CoreGraphics (`drawRect`) |
| Linux / X11 | OpenGL through GLX | X11 images |

Rasterization stays on the CPU. Drawing is the same in every mode, and
GPU and software output are pixel-identical. The GPU part is moving and
compositing the frame. A GPU vector backend for Canvas would be a separate
project.

## Partial repaint

Windows track dirty regions in device pixels. An editor can repaint and
present part of itself:

```cpp
// From tick(): animate a meter without repainting the editor.
bool tick() override {
    if (meterChanged()) invalidateRegion(meterBounds);  // logical coordinates
    return false;  // true still means "repaint everything"
}
```

`invalidateRegion` falls back to a full `invalidate()` where a window cannot
track regions. Each partial frame calls `Editor::paint` with the editor's full
logical bounds and a canvas clipped to the dirty rectangles, so layout code
needs no changes. Dirty rectangles are expanded by a pixel to cover
antialiasing. At most eight are kept, and nearby ones are merged; dense
updates are painted as a single bounding rectangle. Partial and full
repaints produce identical pixels (`cell_ui_presentation` checks this at
scales 1, 1.5 and 2).

Partial repaint only helps editors that paint opaquely. An editor that
draws translucent layers over the previous frame without first painting
its background behaves the same as with a full repaint today.

## Layers

A partial repaint still calls `paint` for the whole editor, which walks the
whole scene. Content that changes every frame over a still background
(meters, waveforms, scopes, playheads) can be a **layer** instead. The
window keeps a copy of the pixels `paint` drew under each layer. A layer
refresh writes that copy back and draws only the layer, and `paint` is not
called.

```cpp
std::vector<cell::ui::LayerInfo> layerList{{1, meterBounds}, {2, scopeBounds}};
std::span<const cell::ui::LayerInfo> layers() const noexcept override { return layerList; }
void paint(Canvas& c, Rect bounds) override { /* background, frames, labels; not the meter */ }
void paintLayer(std::uint32_t id, Canvas& c, Rect bounds) override {
    if (id == 1) drawMeter(c, bounds, level);
    else drawScope(c, bounds, samples);
}
bool tick() override {
    if (pullMeter()) refreshLayer(1);
    if (pullScope()) refreshLayer(2);
    return false;
}
```

- Layers may be translucent. They always draw over a clean copy of the
  background, so they never pile up on their own previous frame.
- When `paint` repaints any area under a layer, the window saves the new
  background and redraws the layer on top.
- Overlapping layers redraw together.
- Changing the layer list or a layer's bounds repaints the whole editor
  once. Call `invalidate()` after such a change.
- Screenshots and offscreen renders use `cell::ui::paintWithLayers`, which
  draws the same picture. `auditAccessibility` uses it as well.
- `presentationStats()` reports `layerOnlyFrames` and `layerPaints`.

**Widget editors** call `component.setPaintsAsLayer(true)` on a meter or
scope component. Its `repaint()` then redraws only that component and its
children, clipped by their ancestors, instead of repainting the whole widget
tree. Ancestor opacity does not apply to a layer.

On an editor whose background is 1,500 shapes, measured on Linux at 1x:

| Meter update | Time |
| --- | --- |
| `invalidateRegion(meter)` | 2.0 ms |
| `refreshLayer(meter)` | 0.011 ms |

Compositing still runs on the CPU. Only the layer's rectangle is uploaded to
the GPU presenter, so layers work the same with every backend.

`cell_ui_layers` covers layer-only refreshes, partial repaints under a
layer, overlap, moves, removal, fractional scale, and widget layers. In
every case it compares the result with a fresh full render. On Linux it also
checks layer-only frames in the X11 and OpenGL windows. The Windows and
macOS windows use the same compositor, but have not yet been run.

## Frame rate

Windows follow the refresh rate of the monitor they are on, up to a limit:

```cpp
window.setFrameRateLimit(60);   // default
window.setFrameRateLimit(0);    // the display's rate (120 Hz on ProMotion), at most 240
window.setFrameRateLimit(30);   // save power
```

`presentationStats()` reports `displayRefreshRate` (0 when unknown) and
`targetFrameRate`. An unknown or implausible refresh rate counts as 60 Hz.

| Platform | Refresh rate from | Frames driven by |
| --- | --- | --- |
| Windows | `EnumDisplaySettings` for the window's monitor, re-read when the display changes, the DPI changes or a move ends | `SetTimer` at just under one frame |
| macOS | `NSScreen.maximumFramesPerSecond` (macOS 12+), re-read about every two seconds | `NSTimer` at the frame interval |
| Linux | XRandR 1.2 mode timing for the monitor holding most of the window, re-read at most once a second after moves | the host's timer, calling `poll()` |

- **Linux hosts:** CLAP and VST3 adapters register their host timers with
  `window.frameInterval()` instead of a fixed 33 ms. `poll()` keeps frames
  on schedule, so a host that polls every few milliseconds still gets
  exactly the target rate. A host slower than the target gets a frame on
  every call.
- **Windows:** `SetTimer` fires on the system timer tick, which is 15.6 ms
  unless the host has raised the timer resolution (many DAWs do). Without
  that, frames stop at about 64 per second whatever the limit.
- **Never blocking:** nothing waits for vertical blank on the host's GUI
  thread. Frames follow the display's *rate*, but they are not locked to
  its vblank.
- **Tearing:** Direct3D's flip model and Metal are composited and do not
  tear. The OpenGL presenter keeps a swap interval of 0, so a Linux desktop
  without a compositor can tear.

`cell_ui_frame_pacing` covers:
- Rate selection: limits, bounds, and timer jitter.
- Exact pacing with 1 ms and 33 ms callers.
- A native window polled every 2 ms. It runs 20 and 50 fps for limits of
  20 and 50.
- Refresh detection: on a virtual X server the test adds a 75 Hz XRandR mode
  and checks that the window reads it. It refuses to run on real monitors.

The Windows and macOS readers are compiled in CI, but not yet checked on
real displays.

## Choosing and observing the backend

```cpp
cell::ui::Window window(editor);
window.setPresentation(cell::ui::WindowPresentation::automatic);  // default
window.open(parent, width, height);
const auto stats = window.presentationStats();
// stats.backend: e.g. "Direct3D 11 (NVIDIA ...)", "Metal (Apple M2)",
//                "OpenGL (GLX, Mesa ...)" or a software name
// stats.gpu, stats.fallbackReason, frames, partialFrames,
// lastPresentedPixels, last/worst paint and present milliseconds
```

- `automatic` uses the GPU presenter when it can be created and the
  software path otherwise.
- `gpu` behaves the same, but records the fallback as a requested-GPU failure.
- `software` never touches the GPU.
- Setting the environment variable `CELL_UI_PRESENTER=software` (or `gpu`)
  overrides the product's choice, so a user can get past a GPU driver
  problem without a rebuild.

If a GPU presenter fails after it starts (a removed device, a vanished
drawable, a driver error), that window switches to the software path for
the rest of its life and records why. The editor is never left blank.

## Host safety

- **No new link dependencies.** d3d11.dll, libGL.so.1 and Metal are loaded
  or linked only by Cell's UI target; libGL and d3d11 are opened at runtime
  and never unloaded.
- **The host's GUI thread never waits on the display.** Vsync is off
  (`Present(0)`, `glXSwapInterval 0`, `displaySyncEnabled = NO`), and
  Direct3D's frame latency is one. Cell already paces frames with its own
  timer.
- **Host GL state is preserved.** The GLX presenter restores whatever GL
  context, drawables and display the host had current.
- **X11 errors stay local.** A temporary error handler is installed only
  around GLX calls. Errors for other connections pass to the host's
  handler, and the previous handler is restored before returning.
- **Embedded visuals.** The GLX configuration always matches the visual
  the host gave the editor window, including 32-bit ARGB hosts.
- Alt+Enter is never taken by DXGI. Layer animations are disabled on
  macOS host resizes.

## Validation status

- Linux: tested under Xvfb with Mesa llvmpipe. Both presenters are read
  back from the screen and match the surface exactly, in RGB and ARGB32
  host windows, for full and partial frames. llvmpipe is software OpenGL,
  so its timings say nothing about real GPU performance.
- Windows: type-checked against the Windows SDK headers. The `windows-ui`
  CI job builds it with MSVC and checks the Direct3D frame texture
  pixel for pixel on windows-2022.
- macOS: the `macos-ui` CI job (Apple silicon and Intel) is the first
  build. It checks the Metal frame texture pixel for pixel, and the
  window's backend and partial frames.
- Not yet: real DAW hosts, hybrid-GPU laptops, remote desktop sessions,
  Wayland (XWayland uses the X11 path), and measured CPU savings in
  products.
