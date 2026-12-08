# Cell Framework r39

Cell Framework r39 is the 0.2.0 source SDK release.

- Build supported JSFX and Lua effects as native plug-ins using Cell’s script examples. The REAPER session bridge connects JSFX and native plug-ins, and the bank fixtures exercise SysEx import, recall and export through CLAP, VST3 and AUv3.
- Use portable tempo, meter and key timelines and sample-accurate transport between plug-ins and hosts. Controller mappings use the shared edit session, and archived graph assets can be checked against trusted manifests.
- Apply offline pitch shifts while preserving source duration and sample origin. Use calibrated VU, peak hold and gain reduction displays in the Designer and exported editors.
- Build original experimental VST 2.4 compatibility targets for deprecated hosts. The macOS CMake toolchain supports Intel and Apple Silicon targets using Xcode.
- Use portable joining threads, locale-independent numeric parsing and paired convolution with independent filter state. Legacy preset migration preserves its two float32 rounding points with FMA enabled.

The release archive includes the independent C++20 SDK, examples, tests, documentation and source manifest. See the SDK validation notes for platform and host coverage.
