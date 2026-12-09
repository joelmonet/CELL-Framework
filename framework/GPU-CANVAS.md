# GPU canvas (experimental, Linux and OpenGL)

By default Cell draws with Blend2D on the CPU and uses the GPU only to put the
finished frame on screen (see `PRESENTATION.md`). The GPU canvas is a
prototype that draws the editor itself on the GPU. It is off unless asked
for:

```sh
CELL_UI_CANVAS=gpu ./my-standalone        # or set it in the host's environment
```

With it, a Linux window draws through OpenGL 3.3 straight into a framebuffer
and presents that. No Blend2D frame exists, and nothing is uploaded.
`presentationStats().backend` reads `OpenGL canvas (<renderer>)`. If the
context, the shaders or the framebuffers fail, the window says why in
`fallbackReason` and uses the normal path. Windows and macOS ignore the
variable.

## How it works

- **Same Canvas, same geometry.** Canvas draws through a small `DrawTarget`
  interface (`src/ui/draw_target.hpp`) with two implementations: Blend2D
  (`BlendTarget`) and the GPU (`GpuTarget`). The GPU target still builds
  shapes, strokes and glyph outlines with Blend2D on the CPU, so caps, joins,
  rounded corners and text shaping are identical. It then transforms the
  outline to device pixels and flattens curves to 0.1 px.
- **Exact area coverage.** For every pixel at or right of a line segment, the
  first pass adds the signed area of that pixel lying right of the segment.
  It uses a closed form, so each pixel's result is exact, and the sum is the
  pixel's covered area. This is the same kind of analytic antialiasing
  Blend2D uses, and it is why the two agree so closely. Nonzero and even-odd
  fill rules are both supported.
- **Resolve.** A second pass turns coverage into colour. It applies the paint
  (solid, linear, radial or conic gradient through a 256-entry table, or an
  image with nearest or bilinear sampling and pad, repeat or reflect), the
  clip (with fractional coverage at the clip's edges), global opacity and
  the blend mode.
- **Partial repaints and layers.** Dirty rectangles are repainted with the
  canvas clipped to them. A layer refresh repaints its rectangle, background
  included, on the GPU.

## How close it is

`cell_gpu_canvas` draws every scene with both canvases and compares them,
at 1x and 2x. The scenes are:
- Rectangles at fractional positions.
- Rounded rectangles and strokes.
- Circles, ellipses, lines and polylines.
- Linear, radial and conic gradients.
- Text at 9–72 px, bold, monospaced and sheared.
- Rotation, scale, skew and clips.
- Images: scaled, cropped, nearest-neighbour and tiled.
- Opacity.
- SVG icons.
- The whole control gallery example in four layouts.

Typical results:

| Scene | Pixels off by more than 8/255 | Pixels off by more than 32/255 | Largest difference |
| --- | --- | --- | --- |
| Control gallery | 0.005–0.009 % | 0 | 16 |
| Text | 0.02–0.05 % | 0 | 18 |
| Circles | 0.2–0.5 % | 0 | 23 |
| Rectangles, lines, images | 0 | 0 | 1–3 |

The remaining differences sit on curved edges. Blend2D and the GPU canvas
approximate curves with slightly different line segments. The test fails if
more than 1 % of pixels are off by more than 8/255, or more than 0.2 % by
more than 32/255.

The same test opens a real window with the GPU canvas and reads it back from
the X server. It matches Blend2D after the first frame, a layer refresh and a
partial repaint.

**Blend modes.** The GPU canvas implements multiply and screen. The test
checks them against their formulas. Blend2D's portable pipeline
(`BLEND2D_NO_JIT`, which Cell's CI uses) implements only source-copy and
source-over and ignores the rest, so `PaintBlend::multiply` and `screen`
currently draw nothing on the CPU in those builds. Multiply on the GPU is
exact over opaque pixels. Over translucent pixels it leaves out the source
term that falls on the destination's transparent part.

## What is not done

- **Speed is unmeasured.** The only GPU here is llvmpipe, which runs OpenGL
  on the CPU, so the timings the test prints say nothing about real
  hardware. The design is also not tuned yet:
  - Every path takes two passes and two framebuffer switches.
  - Image textures are uploaded once per frame.
  - Uniforms are set per path.
  - There is no glyph cache.

  Batching paths that do not overlap, and caching glyph coverage, are the
  obvious next steps.
- **Only Linux.** Direct3D 11 and Metal need the same two shaders ported
  (HLSL and MSL) and a context like `GlxContext`. The `DrawTarget` and
  `GpuTarget` code is not specific to OpenGL beyond `GpuRenderer`.
- **Clip.** The clip is a rectangle: the bounding box of the clip rectangle
  after transformation, as with Blend2D's axis-aligned clips.
- **Wayland.** The GPU canvas needs GLX (X11 or XWayland).
