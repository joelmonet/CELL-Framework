# Experimental VST 2.4 compatibility

CELL's experimental adapter targets 64-bit legacy hosts and software that
still use the VST 2.x plug-in interface, including the OBS VST 2.x audio
filter. It supports mono and stereo effects. The C++20 adapter uses a small
set of CELL-authored binary interface declarations for host callbacks, audio
processing, parameters and state.

## Build the reference plug-in

From the SDK source root on macOS, with CMake and Xcode installed:

```sh
cmake -S framework -B build-vst2 -G Xcode \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/framework/cmake/toolchains/macos.cmake" \
  -DCELL_SDK_EXAMPLES=ON -DCELL_SDK_TESTS=ON -DCELL_GAIN_VST2_EXPERIMENTAL=ON
cmake --build build-vst2 --config Release --target CellGain_VST2 cell_vst2_host
ctest --test-dir build-vst2 -C Release -R '^cell_vst2_host$' --output-on-failure
```

The toolchain uses the active Xcode macOS SDK and defaults to a macOS 15.0
deployment target. Use `CMAKE_OSX_DEPLOYMENT_TARGET` to set the minimum for
your product. The default architecture follows the build host. Set
`-DCMAKE_OSX_ARCHITECTURES=arm64`, `x86_64`, or `"arm64;x86_64"` for an
explicit architecture or universal bundle. A legacy host and the plug-in
must run with matching architectures.
For Xcode versions that need the SDK's floating-point parsing fallback,
set `CELL_FAST_FLOAT_INCLUDE_DIR` to a fast_float checkout's `include`
directory, as the Apple CI jobs do.

On Linux and Windows, omit the Xcode generator and toolchain arguments.
The example builds a `.vst` bundle on macOS, `.dll` on Windows and `.so`
on Linux. For host testing, install the artifact in a supported VST 2.x
scan path and select it as a VST 2.x filter. Consult the
[OBS VST 2.x filter guide](https://obsproject.com/kb/vst-2-x-plugin-filter)
for its scan paths. The headless reference effect is intended for build
and audio-routing checks. A product with a graphical editor can use the
adapter's existing `UI` option.

## Use from a CELL project

```cmake
cell_add_vst2_plugin(MyLegacyEffect
    PROCESSOR my_processor ID com.example.legacy NAME "My Legacy Effect"
    VST2_EXPERIMENTAL VST2_ID 0x45784131)
```

Use your product's established numeric ID when maintaining compatibility
with existing sessions. The experimental build uses CELL sources under
Apache 2.0. Developers who already have the original Steinberg SDK can
instead use the existing `VST2_SDK` option and supply it separately.
Production distribution and branding remain subject to the terms that
apply to your product.

The CI probe opens the plug-in by its binary entry point. On macOS it loads
the `.vst` through CFBundle, as OBS does. It processes audio using the
mains-on lifecycle used by OBS and checks parameters, state recall and
mono negotiation. The workflow targets Intel and Apple Silicon
macOS, Windows x64 and Linux x64. Compatibility with specific host releases
depends on testing inside those hosts.
