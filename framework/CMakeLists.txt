cmake_minimum_required(VERSION 3.24)
project(CellFramework VERSION 0.2.0 LANGUAGES CXX)

# This entry point is deliberately independent of the Sound Cell lab project.
# It does not configure, fetch or link any product or instrument engine.
if(CELL_MACOS_ZIG)
    # A reused build directory may still load the old standalone ranlib path.
    set(CMAKE_RANLIB "")
endif()
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
find_package(Threads REQUIRED)
get_filename_component(CELL_FRAMEWORK_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
option(CELL_SDK_STATE "Build generic legacy-state readers and migration support" ON)
option(CELL_SDK_UI "Build renderer/native windows using an installed Blend2D" OFF)
option(CELL_SDK_WEBVIEW "Build optional native system WebView hosting" OFF)
option(CELL_SDK_EXAMPLES "Build the independent SDK examples" OFF)
option(CELL_SDK_AUV3_EXAMPLE "Build the Apple AUv3 reference effect and its containing app" OFF)
option(CELL_SDK_TESTS "Build framework contract/header checks" OFF)
option(CELL_SDK_REAPER_SESSION_LINK "Build the optional REAPER JSFX Session Link extension" OFF)
option(CELL_SDK_AUDIO_DEVICE "Build optional native device I/O" OFF)
option(CELL_SDK_EXPERIMENTAL_PULSE_REMAINDERS "Test deferring small PulseAudio playback writes" OFF)
option(CELL_SDK_MACOS_IO "Build the narrow native macOS audio and MIDI adapters" OFF)
set(CELL_MACOS_VIEW_CLASS "" CACHE STRING "Product-specific Objective-C class for the static macOS editor")
option(CELL_SDK_NETWORK_AUTH "Build authenticated UDP audio sessions with OpenSSL Crypto" OFF)
option(CELL_SDK_KSP "Build the independent bounded KSP language runtime" ON)
option(CELL_SDK_ARA_SOURCE "Build direct ARA source access using a separately supplied ARA SDK" OFF)
set(CELL_ARA_SDK_PATH "" CACHE PATH "Root containing ARA_API/ARAInterface.h")
set(CELL_FAST_FLOAT_INCLUDE_DIR "" CACHE PATH "Optional fast_float include directory for toolchains without floating-point from_chars")
set(CELL_SDK_MACOS_SOURCE_ARCHIVE "" CACHE FILEPATH "Matching Cell source ZIP for the installed local macOS builder")
set(CELL_MINIAUDIO_INCLUDE_DIR "" CACHE PATH "Directory containing the separately licensed miniaudio.h")

if(CELL_MACOS_ZIG AND CELL_SDK_WEBVIEW)
    message(FATAL_ERROR "The Cell Zig macOS toolchain does not build the WebView component. Use the native macOS SDK build for Designer editors.")
endif()

if((ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS") AND (CELL_SDK_UI OR CELL_SDK_WEBVIEW))
    message(FATAL_ERROR "Cell's desktop UI and WebView targets are unavailable on ${CMAKE_SYSTEM_NAME}. Provide the presentation layer in your mobile app.")
endif()


add_library(cell_core STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/wavetable.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/midi_devices.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/pitch_detection.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/memory.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/midi_tools.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/plugin.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/realtime_guard.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/hot_reload.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/files.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/json.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/portable_graph.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/graph_workers.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/session_link.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/musical_timeline.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/jobs.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/read_ahead.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/history.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/state_transfer.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/assets.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/thumbnails.cpp")
add_library(Cell::Core ALIAS cell_core)
add_library(cell::core ALIAS cell_core)
set_target_properties(cell_core PROPERTIES EXPORT_NAME Core POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/CellCompilerContract.cmake")
cell_apply_compiler_contract(cell_core)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/CellNativeServices.cmake")
cell_add_native_core(cell_core "${CELL_FRAMEWORK_SOURCE_ROOT}")
if(ANDROID OR CELL_FAST_FLOAT_INCLUDE_DIR)
    if(NOT EXISTS "${CELL_FAST_FLOAT_INCLUDE_DIR}/fast_float/fast_float.h")
        message(FATAL_ERROR "Set CELL_FAST_FLOAT_INCLUDE_DIR to the fast_float checkout's include directory.")
    endif()
    target_include_directories(cell_core PRIVATE "${CELL_FAST_FLOAT_INCLUDE_DIR}")
    target_compile_definitions(cell_core PRIVATE CELL_USE_FAST_FLOAT)
endif()
cell_add_audio_files("${CELL_FRAMEWORK_SOURCE_ROOT}")
target_sources(cell_audio_files PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/graph_project.cpp")
target_include_directories(cell_core PUBLIC
    $<BUILD_INTERFACE:${CELL_FRAMEWORK_SOURCE_ROOT}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(cell_core PUBLIC Threads::Threads)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(cell_core PRIVATE rt)
endif()
if(CELL_SDK_NETWORK_AUTH)
    find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)
    add_library(cell_network_auth STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/network_audio_session.cpp")
    add_library(Cell::NetworkAudio ALIAS cell_network_auth)
    set_target_properties(cell_network_auth PROPERTIES EXPORT_NAME NetworkAudio POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(cell_network_auth PUBLIC Cell::Core PRIVATE OpenSSL::Crypto)
    cell_apply_compiler_contract(cell_network_auth)
endif()
if(MSVC)
    target_compile_options(cell_core PRIVATE /W4 /utf-8)
    target_compile_definitions(cell_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(cell_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(cell_dsp INTERFACE)
add_library(Cell::DSP ALIAS cell_dsp)
add_library(cell::dsp ALIAS cell_dsp)
set_target_properties(cell_dsp PROPERTIES EXPORT_NAME DSP)
target_link_libraries(cell_dsp INTERFACE cell_core)
add_library(cell_wrappers STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/wrappers/runtime.cpp")
add_library(Cell::Wrappers ALIAS cell_wrappers)
add_library(cell::wrappers ALIAS cell_wrappers)
set_target_properties(cell_wrappers PROPERTIES EXPORT_NAME Wrappers POSITION_INDEPENDENT_CODE ON)
target_link_libraries(cell_wrappers PUBLIC cell_core)
# Hosting other plug-ins (CLAP). CLAP headers stay private to the library.
add_library(cell_hosting STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/hosting/clap_host.cpp")
add_library(Cell::Hosting ALIAS cell_hosting)
add_library(cell::hosting ALIAS cell_hosting)
set_target_properties(cell_hosting PROPERTIES EXPORT_NAME Hosting POSITION_INDEPENDENT_CODE ON)
target_include_directories(cell_hosting PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/third_party/clap/include")
target_link_libraries(cell_hosting PUBLIC cell_core PRIVATE ${CMAKE_DL_LIBS})
# Licensing and activation: Ed25519-signed license tokens, no dependencies.
add_library(cell_licensing STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/licensing/licensing.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/licensing/ed25519.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/licensing/sha512.cpp")
add_library(Cell::Licensing ALIAS cell_licensing)
set_target_properties(cell_licensing PROPERTIES EXPORT_NAME Licensing POSITION_INDEPENDENT_CODE ON)
target_link_libraries(cell_licensing PUBLIC cell_core)
if(WIN32)
    target_link_libraries(cell_licensing PRIVATE advapi32)
endif()
if(NOT ANDROID AND (NOT APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
    add_executable(cell-license "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/license_tool.cpp")
    target_link_libraries(cell-license PRIVATE cell_licensing)
    install(TARGETS cell-license RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/cmake/CellGraphics.cmake")
cell_add_graphics("${CELL_FRAMEWORK_SOURCE_ROOT}")
set(CELL_SDK_EXPORTS cell_core cell_audio_files cell_dsp cell_wrappers cell_graphics cell_hosting cell_licensing)
# Keep the hooks in a portable archive. Load the entire archive so the
# allocator replacements and registration run in checking builds.
add_library(cell_realtime_guard_hooks STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/realtime_guard_hooks.cpp")
add_library(Cell::RealtimeGuardHooks ALIAS cell_realtime_guard_hooks)
set_target_properties(cell_realtime_guard_hooks PROPERTIES EXPORT_NAME RealtimeGuardHooks POSITION_INDEPENDENT_CODE ON)
cell_apply_compiler_contract(cell_realtime_guard_hooks)
target_link_libraries(cell_realtime_guard_hooks PUBLIC cell_core ${CMAKE_DL_LIBS})
add_library(cell_realtime_guard INTERFACE)
add_library(Cell::RealtimeGuard ALIAS cell_realtime_guard)
set_target_properties(cell_realtime_guard PROPERTIES EXPORT_NAME RealtimeGuard)
target_link_libraries(cell_realtime_guard INTERFACE "$<LINK_LIBRARY:WHOLE_ARCHIVE,Cell::RealtimeGuardHooks>")
# Linux: route the binary's own C allocation calls through the hooks.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(cell_realtime_guard INTERFACE
        "LINKER:--wrap=malloc,--wrap=free,--wrap=calloc,--wrap=realloc,--wrap=posix_memalign,--wrap=aligned_alloc")
endif()
list(APPEND CELL_SDK_EXPORTS cell_realtime_guard cell_realtime_guard_hooks)
set(CELL_SDK_ANDROID_MIDI OFF)
if(ANDROID AND (CMAKE_SYSTEM_VERSION VERSION_GREATER_EQUAL 33 OR ANDROID_PLATFORM_LEVEL VERSION_GREATER_EQUAL 33))
    set(CELL_SDK_ANDROID_MIDI ON)
    add_library(cell_android_midi STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/android_ump.cpp")
    add_library(Cell::AndroidMidi ALIAS cell_android_midi)
    set_target_properties(cell_android_midi PROPERTIES EXPORT_NAME AndroidMidi POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(cell_android_midi PUBLIC Cell::Core PRIVATE amidi)
    cell_apply_compiler_contract(cell_android_midi)
    list(APPEND CELL_SDK_EXPORTS cell_android_midi)
endif()
if(CELL_SDK_NETWORK_AUTH)
    list(APPEND CELL_SDK_EXPORTS cell_network_auth)
endif()
if(CELL_SDK_WEBVIEW)
    if(APPLE)
        enable_language(OBJCXX)
    endif()
    include("${CMAKE_CURRENT_LIST_DIR}/cmake/CellWebView.cmake")
    cell_add_webview("${CELL_FRAMEWORK_SOURCE_ROOT}")
    list(APPEND CELL_SDK_EXPORTS cell_webview)
endif()
if(CELL_SDK_KSP)
    add_library(cell_ksp STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ksp.cpp")
    add_library(Cell::KSP ALIAS cell_ksp)
    set_target_properties(cell_ksp PROPERTIES EXPORT_NAME KSP POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(cell_ksp PUBLIC cell_core)
    list(APPEND CELL_SDK_EXPORTS cell_ksp)
endif()
if(CELL_SDK_ARA_SOURCE)
    if(NOT EXISTS "${CELL_ARA_SDK_PATH}/ARA_API/ARAInterface.h")
        message(FATAL_ERROR "Cell::ARASource requires CELL_ARA_SDK_PATH with the official ARA API headers")
    endif()
    add_library(cell_ara_source STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ara/source_reader.cpp")
    add_library(Cell::ARASource ALIAS cell_ara_source)
    set_target_properties(cell_ara_source PROPERTIES EXPORT_NAME ARASource
        POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    cell_apply_compiler_contract(cell_ara_source)
    target_include_directories(cell_ara_source PUBLIC
        $<BUILD_INTERFACE:${CELL_FRAMEWORK_SOURCE_ROOT}/include>
        $<BUILD_INTERFACE:${CELL_ARA_SDK_PATH}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_link_libraries(cell_ara_source PRIVATE Threads::Threads)
    list(APPEND CELL_SDK_EXPORTS cell_ara_source)
endif()
if(CELL_SDK_MACOS_IO OR (CELL_SDK_AUDIO_DEVICE AND CELL_MACOS_ZIG))
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        message(FATAL_ERROR "CELL_SDK_MACOS_IO requires a macOS target")
    endif()
    add_library(cell_macos_io STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/macos/core_audio.cpp"
        "${CELL_FRAMEWORK_SOURCE_ROOT}/src/macos/core_midi.cpp")
    add_library(Cell::MacOSIO ALIAS cell_macos_io)
    set_target_properties(cell_macos_io PROPERTIES EXPORT_NAME MacOSIO POSITION_INDEPENDENT_CODE ON)
    target_compile_options(cell_macos_io PRIVATE -fblocks)
    target_link_libraries(cell_macos_io PUBLIC cell_core)
    list(APPEND CELL_SDK_EXPORTS cell_macos_io)
    if(CELL_MACOS_ZIG)
        include(cmake/CellCoreMidiPackets.cmake)
        cell_add_core_midi_packets()
        list(APPEND CELL_SDK_EXPORTS cell_core_midi_packets)
        install(DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/macos-midi"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Cell/toolchains")
    endif()
endif()
if(CELL_SDK_AUDIO_DEVICE)
    include("${CELL_FRAMEWORK_SOURCE_ROOT}/cmake/CellAudioDevice.cmake")
    cell_add_audio_device("${CELL_FRAMEWORK_SOURCE_ROOT}" "${CELL_MINIAUDIO_INCLUDE_DIR}")
    if(CELL_SDK_EXPERIMENTAL_PULSE_REMAINDERS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(cell_audio_device PRIVATE CELL_EXPERIMENTAL_PULSE_REMAINDERS)
    endif()
    list(APPEND CELL_SDK_EXPORTS cell_audio_device)
endif()

if(CELL_SDK_STATE)
    add_library(cell_legacy_state STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/legacy_state.cpp")
    add_library(cell_state_migration STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/state_migration.cpp")
    add_library(cell_state INTERFACE)
    add_library(cell_state_tree STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/state_tree.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/xml.cpp")
    add_library(Cell::StateTree ALIAS cell_state_tree)
    target_link_libraries(cell_state_tree PUBLIC cell_legacy_state)
    set_target_properties(cell_state_tree PROPERTIES EXPORT_NAME StateTree POSITION_INDEPENDENT_CODE ON)
    add_library(Cell::LegacyState ALIAS cell_legacy_state)
    add_library(Cell::StateMigration ALIAS cell_state_migration)
    add_library(Cell::State ALIAS cell_state)
    target_link_libraries(cell_legacy_state PUBLIC cell_core)
    target_link_libraries(cell_state_migration PUBLIC cell_legacy_state)
    target_link_libraries(cell_state INTERFACE cell_state_migration cell_state_tree)
    set_target_properties(cell_legacy_state PROPERTIES EXPORT_NAME LegacyState POSITION_INDEPENDENT_CODE ON)
    set_target_properties(cell_state_migration PROPERTIES EXPORT_NAME StateMigration POSITION_INDEPENDENT_CODE ON)
    set_target_properties(cell_state PROPERTIES EXPORT_NAME State)
    list(APPEND CELL_SDK_EXPORTS cell_legacy_state cell_state_migration cell_state_tree cell_state)
endif()

set(CELL_SDK_NEEDS_X11 OFF)
set(CELL_SDK_NEEDS_XI2 OFF)
if(CELL_SDK_UI)
    # Consumers choose/install the renderer independently. This path never
    # fetches dependencies or silently configures the Sound Cell products.
    if(NOT TARGET blend2d::blend2d)
        if(CELL_MACOS_ZIG)
            if(NOT IS_DIRECTORY "${blend2d_DIR}")
                message(FATAL_ERROR "Set blend2d_DIR to a local Blend2D CMake package built for this macOS slice")
            endif()
            find_package(blend2d CONFIG REQUIRED PATHS "${blend2d_DIR}" NO_DEFAULT_PATH)
        else()
            find_package(blend2d CONFIG REQUIRED)
        endif()
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_library(cell_ui STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/canvas.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/instrument_controller.cpp"
        "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/presentation.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/accessibility.cpp"
        "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/accessibility_audit.cpp")
    cell_add_ui_effects(cell_ui "${CELL_FRAMEWORK_SOURCE_ROOT}")
    target_sources(cell_ui PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/skin_scene.cpp")
    add_library(Cell::UI ALIAS cell_ui)
    add_library(cell::ui ALIAS cell_ui)
    set_target_properties(cell_ui PROPERTIES EXPORT_NAME UI POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(cell_ui PUBLIC cell_core PRIVATE blend2d::blend2d)
    cell_add_native_ui(cell_ui "${CELL_FRAMEWORK_SOURCE_ROOT}")
    if(APPLE)
        if(CELL_MACOS_VIEW_CLASS)
            if(NOT CELL_MACOS_VIEW_CLASS MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
                message(FATAL_ERROR "CELL_MACOS_VIEW_CLASS must be an Objective-C identifier")
            endif()
            target_compile_definitions(cell_ui PRIVATE "CELL_MACOS_VIEW_CLASS=${CELL_MACOS_VIEW_CLASS}")
        endif()
        set(window_source "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/window_macos.mm")
        target_sources(cell_ui PRIVATE "${window_source}")
        set_source_files_properties("${window_source}" PROPERTIES COMPILE_FLAGS "-fobjc-arc")
        if(CELL_MACOS_ZIG)
            # Zig's Clang frontend compiles these static objects. CMake's
            # OBJCXX tool discovery also requires Apple's install_name_tool,
            # which this build does not use.
            set_source_files_properties("${window_source}" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/file_dialog_macos.mm"
                PROPERTIES LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc -fblocks")
            set(appkit_abi "${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/macos-ui")
            set(installed_appkit_abi "${CMAKE_INSTALL_LIBDIR}/cmake/Cell/toolchains/macos-ui")
            target_compile_definitions(cell_ui PRIVATE CELL_MACOS_ZIG_UI=1)
            target_include_directories(cell_ui PRIVATE "${appkit_abi}")
            foreach(stub IN ITEMS AppKit Foundation CoreGraphics libobjc)
                target_link_libraries(cell_ui PRIVATE
                    "$<BUILD_INTERFACE:${appkit_abi}/${stub}.tbd>"
                    "$<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${installed_appkit_abi}/${stub}.tbd>")
            endforeach()
            install(DIRECTORY "${appkit_abi}/" DESTINATION "${installed_appkit_abi}" FILES_MATCHING PATTERN "*.tbd")
        else()
            enable_language(OBJCXX)
            set_target_properties(cell_ui PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
            set(metal_source "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/presenter_metal.mm")
            target_sources(cell_ui PRIVATE "${metal_source}")
            set_source_files_properties("${metal_source}" PROPERTIES COMPILE_FLAGS "-fobjc-arc")
            target_link_libraries(cell_ui PRIVATE "-framework Cocoa" "-framework CoreGraphics" "-framework Metal" "-framework QuartzCore")
        endif()
    elseif(WIN32)
        target_sources(cell_ui PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/window_windows.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/platform_transfer_windows.cpp"
            "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/presenter_d3d11.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/uia_bridge.cpp")
        # d3d11.dll and UIAutomationCore.dll are loaded at runtime.
        target_link_libraries(cell_ui PRIVATE user32 gdi32 ole32 oleaut32 shell32 uuid advapi32)
    else()
        find_package(X11 REQUIRED COMPONENTS X11_xcb xcb)
        target_sources(cell_ui PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/window_linux.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/platform_transfer_linux.cpp"
            "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/presenter_glx.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/atspi_bridge.cpp"
            "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/dbus_runtime.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/system_accessibility_linux.cpp"
            "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/display_rate_linux.cpp"
            # Experimental GPU canvas (OpenGL 3.3 core); opt in with CELL_UI_CANVAS=gpu.
            "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/gpu_canvas.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/gl_context_linux.cpp"
            # Wayland top-level windows; libwayland-client is opened at run time.
            "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/wayland_runtime.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui/window_wayland.cpp")
        # libGL (GLX presenter) and libdbus (AT-SPI) are opened at runtime;
        # only libdl is linked.
        target_link_libraries(cell_ui PRIVATE X11::X11 X11::X11_xcb X11::xcb ${CMAKE_DL_LIBS})
        if(TARGET X11::Xi)
            target_link_libraries(cell_ui PRIVATE X11::Xi)
            target_compile_definitions(cell_ui PRIVATE CELL_HAS_XI2=1)
            set(CELL_SDK_NEEDS_XI2 ON)
        endif()
        set(CELL_SDK_NEEDS_X11 ON)
    endif()
    list(APPEND CELL_SDK_EXPORTS cell_ui)
endif()

set_property(GLOBAL PROPERTY CELL_ADAPTER_SOURCE_DIR "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats")
set_property(GLOBAL PROPERTY CELL_CLAP_HEADER_ROOT "${CELL_FRAMEWORK_SOURCE_ROOT}/third_party/clap")
set_property(GLOBAL PROPERTY CELL_ALLOCATION_WATCH_DIR "${CELL_FRAMEWORK_SOURCE_ROOT}/tests")
if(NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
    add_executable(cell-doctor-clap "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/doctor_clap.cpp")
    target_include_directories(cell-doctor-clap PRIVATE
        "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats" "${CELL_FRAMEWORK_SOURCE_ROOT}/third_party/clap/include")
    target_link_libraries(cell-doctor-clap PRIVATE Cell::Core ${CMAKE_DL_LIBS})
    if(MINGW)
        target_link_options(cell-doctor-clap PRIVATE -municode)
    endif()
    add_executable(cell-release-clap "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/release_clap.cpp")
    target_include_directories(cell-release-clap PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/third_party/clap/include")
    target_link_libraries(cell-release-clap PRIVATE Cell::Core Cell::AudioFiles ${CMAKE_DL_LIBS})
    if(MINGW)
        target_link_options(cell-release-clap PRIVATE -municode)
    endif()
    install(TARGETS cell-doctor-clap cell-release-clap RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
set_property(GLOBAL PROPERTY CELL_RESOURCE_EMBED_SCRIPT "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/embed_resource.py")
set_property(GLOBAL PROPERTY CELL_JSFX_GENERATOR "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/embed_jsfx.py")
set_property(GLOBAL PROPERTY CELL_LUA_COMPILER "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/embed_lua.py")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/CellAddPlugin.cmake")
if(CELL_SDK_AUV3_EXAMPLE)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        set(auv3_example_dir macos-auv3)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(auv3_example_dir ios-auv3)
    else()
        message(FATAL_ERROR "The AUv3 reference app requires a macOS or iOS build")
    endif()
    enable_language(OBJCXX)
    add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/auv3_gain"
        "${CMAKE_CURRENT_BINARY_DIR}/${auv3_example_dir}")
endif()
if(CELL_SDK_EXAMPLES)
    add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain" "${CMAKE_CURRENT_BINARY_DIR}/gain-example")
    add_executable(cell_graph_demo "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/portable_graph/main.cpp")
    target_link_libraries(cell_graph_demo PRIVATE Cell::DSP Cell::AudioFiles)
    if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        add_executable(cell_graph_callback_probe "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/portable_graph/callback_probe.cpp")
        target_link_libraries(cell_graph_callback_probe PRIVATE Cell::DSP Cell::AudioFiles Threads::Threads)
        if(TARGET Cell::AudioDevice)
            target_link_libraries(cell_graph_callback_probe PRIVATE Cell::AudioDevice)
            target_compile_definitions(cell_graph_callback_probe PRIVATE CELL_GRAPH_DEVICE)
            if(CELL_SDK_EXPERIMENTAL_PULSE_REMAINDERS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
                target_compile_definitions(cell_graph_callback_probe PRIVATE CELL_EXPERIMENTAL_PULSE_REMAINDERS)
            endif()
        endif()
        add_executable(cell_network_audio_loopback "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/network_audio/loopback.cpp")
        target_link_libraries(cell_network_audio_loopback PRIVATE Cell::Core)
        add_executable(cell_network_audio_wave "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/network_audio/wave_stream.cpp")
        target_link_libraries(cell_network_audio_wave PRIVATE Cell::AudioFiles Threads::Threads)
        if(TARGET Cell::NetworkAudio)
            target_link_libraries(cell_network_audio_wave PRIVATE Cell::NetworkAudio)
            target_compile_definitions(cell_network_audio_wave PRIVATE CELL_NETWORK_AUDIO_AUTH)
        endif()
        if(WIN32)
            target_link_libraries(cell_network_audio_loopback PRIVATE ws2_32)
            target_link_libraries(cell_network_audio_wave PRIVATE ws2_32)
        endif()
        if(TARGET Cell::AudioDevice)
            target_link_libraries(cell_network_audio_wave PRIVATE Cell::AudioDevice)
            target_compile_definitions(cell_network_audio_wave PRIVATE CELL_NETWORK_AUDIO_DEVICE)
        endif()
    endif()
    if(ANDROID AND TARGET Cell::AudioDevice)
        add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/android_audio" "${CMAKE_CURRENT_BINARY_DIR}/android-audio-example")
    endif()
    if(CELL_SDK_WEBVIEW)
        add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/webview_editor" "${CMAKE_CURRENT_BINARY_DIR}/web-example")
    endif()
    if(CELL_SDK_UI)
        add_executable(cell_skin_preview "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/native_theme_editor/skin_preview.cpp")
        target_link_libraries(cell_skin_preview PRIVATE Cell::UI)
        install(TARGETS cell_skin_preview RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
        add_executable(cell_popup_menu_layout_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/popup_menu_layout_tests.cpp")
        target_link_libraries(cell_popup_menu_layout_tests PRIVATE Cell::UI)
        add_test(NAME cell_popup_menu_layout COMMAND cell_popup_menu_layout_tests)
        add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/control_gallery" "${CMAKE_CURRENT_BINARY_DIR}/control-gallery")
        add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/native_theme_editor" "${CMAKE_CURRENT_BINARY_DIR}/native-theme-editor")
        add_subdirectory("${CELL_FRAMEWORK_SOURCE_ROOT}/examples/effects_gallery" "${CMAKE_CURRENT_BINARY_DIR}/effects-gallery")
    endif()
endif()
option(CELL_SDK_EXPRESSIVE_MIDI_PROBE "Build the recorded MIDI 2.0 device queue probe" ${CELL_SDK_TESTS})
set(cell_reaper_example "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/reaper_session_link")
if(CELL_SDK_REAPER_SESSION_LINK)
    add_subdirectory("${cell_reaper_example}" reaper-session-link)
    install(TARGETS reaper_cell_session_link
        LIBRARY DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/examples/reaper_session_link"
        RUNTIME DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/examples/reaper_session_link")
endif()
install(FILES
    "${cell_reaper_example}/CMakeLists.txt"
    "${cell_reaper_example}/extension.cpp"
    "${cell_reaper_example}/Cell Session Link.lua"
    "${cell_reaper_example}/Cell Session Send.jsfx"
    "${cell_reaper_example}/Cell Session Receive.jsfx"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/examples/reaper_session_link")
install(FILES
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/CMakeLists.txt"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/CellTrim.jsfx"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/CellTempoDelay.jsfx"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/CellMidiVelocity.jsfx"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/CellSysExBank.jsfx"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/CellSysExBank.lua"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/make_bank_dump.py"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/midi_fixture.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/midi_vst3_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/midi_auv3_check.mm"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/midi_clap_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/render_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/state_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/reaper_tempo_check.py"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/reaper_tempo_setup.lua"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/examples/jsfx_effect")
install(FILES
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/delay/clock.jsfx-inc"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/jsfx_effect/delay/division.jsfx-inc"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/examples/jsfx_effect/delay")
if(CELL_SDK_EXPRESSIVE_MIDI_PROBE)
    add_executable(cell_android_expression_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/android_expression_tests.cpp")
    target_link_libraries(cell_android_expression_tests PRIVATE Cell::Core)
endif()

if(CELL_SDK_TESTS)
    if(CELL_SDK_WEBVIEW)
        add_executable(cell_webview_contract_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/webview_contract_tests.cpp")
        target_link_libraries(cell_webview_contract_tests PRIVATE Cell::WebView)
        add_test(NAME cell_webview_contract COMMAND cell_webview_contract_tests)
    endif()
    enable_testing()
    add_executable(cell_auv3_automation_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/auv3_automation_tests.cpp")
    target_link_libraries(cell_auv3_automation_tests PRIVATE Cell::Core)
    add_test(NAME cell_auv3_automation COMMAND cell_auv3_automation_tests)
    if(TARGET cell_network_audio_loopback AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME cell_network_audio_loopback COMMAND cell_network_audio_loopback)
        set_tests_properties(cell_network_audio_loopback PROPERTIES TIMEOUT 5)
    endif()
    if(TARGET Cell::NetworkAudio AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        add_executable(cell_network_audio_session_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/network_audio_session_tests.cpp")
        target_link_libraries(cell_network_audio_session_tests PRIVATE Cell::NetworkAudio)
        if(WIN32)
            target_link_libraries(cell_network_audio_session_tests PRIVATE ws2_32)
        endif()
        add_test(NAME cell_network_audio_session COMMAND cell_network_audio_session_tests)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND TARGET cell_network_audio_wave AND
       TARGET Cell::AudioDevice AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME cell_network_audio_coreaudio_devices COMMAND cell_network_audio_wave devices coreaudio)
        set_tests_properties(cell_network_audio_coreaudio_devices PROPERTIES TIMEOUT 10)
    endif()

    if(NOT CMAKE_CROSSCOMPILING)
        find_program(CELL_NODE_EXECUTABLE NAMES node nodejs)
        if(CELL_NODE_EXECUTABLE)
            add_test(NAME cell_ui_designer_model COMMAND "${CELL_NODE_EXECUTABLE}"
                "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_designer_model_tests.cjs")
        endif()
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            if(TARGET cell_graph_demo)
                add_test(NAME cell_portable_archive_cli COMMAND "${Python3_EXECUTABLE}"
                    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_portable_archive_cli.py" "$<TARGET_FILE:cell_graph_demo>")
                set_tests_properties(cell_portable_archive_cli PROPERTIES TIMEOUT 30)
            endif()
            if(TARGET cell_graph_callback_probe)
                add_test(NAME cell_graph_callback_probe COMMAND "${Python3_EXECUTABLE}"
                    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_graph_callback_probe.py"
                    "$<TARGET_FILE:cell_graph_demo>" "$<TARGET_FILE:cell_graph_callback_probe>")
                set_tests_properties(cell_graph_callback_probe PROPERTIES TIMEOUT 30)
                if(TARGET Cell::AudioDevice AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
                    add_executable(cell_alsa_restart_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/alsa_restart_tests.cpp")
                    target_link_libraries(cell_alsa_restart_tests PRIVATE Cell::AudioDevice)
                    add_test(NAME cell_graph_usb_playback COMMAND "${Python3_EXECUTABLE}"
                        "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_graph_usb_playback.py"
                        "$<TARGET_FILE:cell_graph_demo>" "$<TARGET_FILE:cell_graph_callback_probe>"
                        "$<TARGET_FILE:cell_alsa_restart_tests>")
                    set_tests_properties(cell_graph_usb_playback PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
                endif()
            endif()
            if(TARGET cell_network_audio_wave)
                add_test(NAME cell_network_audio_wave COMMAND "${Python3_EXECUTABLE}"
                    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_network_audio_wave.py"
                    "$<TARGET_FILE:cell_network_audio_wave>")
                set_tests_properties(cell_network_audio_wave PROPERTIES TIMEOUT 15)
                if(TARGET Cell::AudioDevice AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
                    set(network_device_options)
                    if(TARGET Cell::NetworkAudio)
                        list(APPEND network_device_options --authenticated)
                    endif()
                    add_test(NAME cell_network_audio_devices COMMAND "${Python3_EXECUTABLE}"
                        "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_network_audio_devices.py"
                        "$<TARGET_FILE:cell_network_audio_wave>" ${network_device_options})
                    set_tests_properties(cell_network_audio_devices PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
                endif()
            endif()
            if(TARGET cell_web_bridge_example)
                add_test(NAME cell_web_gesture_replay COMMAND "${Python3_EXECUTABLE}"
                    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_web_gesture_replay.py"
                    "$<TARGET_FILE:cell_web_bridge_example>")
                set_tests_properties(cell_web_gesture_replay PROPERTIES TIMEOUT 30)
            endif()
            add_test(NAME cell_project_generator COMMAND "${Python3_EXECUTABLE}"
                "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_project_generator.py")
            add_test(NAME cell_doctor COMMAND "${Python3_EXECUTABLE}"
                "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_cell_doctor.py")
            add_test(NAME cell_reaper_render COMMAND "${Python3_EXECUTABLE}" -B
                "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_reaper_qualification.py")
            add_test(NAME cell_jsfx_imports COMMAND "${Python3_EXECUTABLE}" -B
                "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/test_embed_jsfx.py")
        endif()
    endif()
    add_executable(cell_web_parameter_bridge_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/web_parameter_bridge_tests.cpp")
    target_link_libraries(cell_web_parameter_bridge_tests PRIVATE Cell::Core)
    add_test(NAME cell_web_parameter_bridge COMMAND cell_web_parameter_bridge_tests)
    add_executable(cell_level_meter_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/level_meter_tests.cpp")
    target_link_libraries(cell_level_meter_tests PRIVATE Cell::Core)
    add_test(NAME cell_level_meter COMMAND cell_level_meter_tests)
    cell_add_graphics_tests("${CELL_FRAMEWORK_SOURCE_ROOT}" ${CELL_SDK_UI})
    add_executable(cell_module_jobs_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/module_jobs_tests.cpp")
    target_link_libraries(cell_module_jobs_tests PRIVATE Cell::Core)
    add_test(NAME cell_module_workers COMMAND cell_module_jobs_tests)
    add_executable(cell_realtime_guard_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/realtime_guard_tests.cpp")
    target_link_libraries(cell_realtime_guard_tests PRIVATE Cell::Core Cell::RealtimeGuard Threads::Threads)
    add_test(NAME cell_realtime_guard COMMAND cell_realtime_guard_tests)
    if(CELL_SDK_UI AND WIN32)
        add_executable(cell_native_windows_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/native_windows_window_tests.cpp")
        target_link_libraries(cell_native_windows_tests PRIVATE Cell::UI)
        add_test(NAME cell_native_windows_lifetime COMMAND cell_native_windows_tests)
        add_executable(cell_windows_surface_presentation_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/windows_surface_presentation_tests.cpp")
        target_link_libraries(cell_windows_surface_presentation_tests PRIVATE Cell::UI user32 gdi32)
        add_test(NAME cell_windows_surface_presentation COMMAND cell_windows_surface_presentation_tests)
        add_executable(cell_windows_accessibility_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/windows_accessibility_tests.cpp")
        target_link_libraries(cell_windows_accessibility_tests PRIVATE Cell::UI user32 ole32 oleaut32 uuid)
        add_test(NAME cell_windows_accessibility COMMAND cell_windows_accessibility_tests)
    endif()
    if(CELL_SDK_UI AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(cell_native_x11_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/native_x11_window_tests.cpp")
        target_include_directories(cell_native_x11_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_native_x11_tests PRIVATE Cell::UI X11::X11 X11::X11_xcb X11::xcb)
        add_test(NAME cell_native_x11_window COMMAND cell_native_x11_tests)
        add_executable(cell_atspi_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/atspi_tests.cpp")
        target_include_directories(cell_atspi_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_atspi_tests PRIVATE Cell::UI X11::X11)
        add_test(NAME cell_atspi COMMAND cell_atspi_tests)
        add_executable(cell_wayland_window_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/wayland_window_tests.cpp")
        target_include_directories(cell_wayland_window_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_wayland_window_tests PRIVATE Cell::UI ${CMAKE_DL_LIBS})
        add_test(NAME cell_wayland_window COMMAND cell_wayland_window_tests)
        add_executable(cell_gpu_canvas_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/gpu_canvas_tests.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/gpu_canvas_window_tests.cpp")
        target_include_directories(cell_gpu_canvas_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_include_directories(cell_gpu_canvas_tests PRIVATE $<TARGET_PROPERTY:blend2d::blend2d,INTERFACE_INCLUDE_DIRECTORIES>)
        target_link_libraries(cell_gpu_canvas_tests PRIVATE Cell::UI Cell::DSP X11::X11)
        # The control gallery example is compiled in; its renamed main() has no
        # implicit return value.
        set_source_files_properties("${CELL_FRAMEWORK_SOURCE_ROOT}/tests/gpu_canvas_tests.cpp" PROPERTIES COMPILE_OPTIONS "-Wno-return-type")
        add_test(NAME cell_gpu_canvas COMMAND cell_gpu_canvas_tests)
        set_tests_properties(cell_gpu_canvas PROPERTIES RESOURCE_LOCK cell_native_display)
    endif()
    if(CELL_SDK_UI)
        add_executable(cell_ui_frame_pacing_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_frame_pacing_tests.cpp")
        target_include_directories(cell_ui_frame_pacing_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_ui_frame_pacing_tests PRIVATE Cell::UI)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_libraries(cell_ui_frame_pacing_tests PRIVATE X11::X11)
        endif()
        add_test(NAME cell_ui_frame_pacing COMMAND cell_ui_frame_pacing_tests)
        set_tests_properties(cell_ui_frame_pacing PROPERTIES RESOURCE_LOCK cell_native_display)
        add_executable(cell_ui_layers_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_layers_tests.cpp")
        target_include_directories(cell_ui_layers_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_ui_layers_tests PRIVATE Cell::UI)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_libraries(cell_ui_layers_tests PRIVATE X11::X11)
        endif()
        add_test(NAME cell_ui_layers COMMAND cell_ui_layers_tests)
        set_tests_properties(cell_ui_layers PROPERTIES RESOURCE_LOCK cell_native_display)
        # Portable partial repaint and the native presenter where supported.
        add_executable(cell_ui_presentation_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_presentation_tests.cpp")
        target_include_directories(cell_ui_presentation_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_ui_presentation_tests PRIVATE Cell::UI)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_libraries(cell_ui_presentation_tests PRIVATE X11::X11)
        endif()
        add_test(NAME cell_ui_presentation COMMAND cell_ui_presentation_tests)
        add_executable(cell_ui_accessibility_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_accessibility_tests.cpp")
        target_include_directories(cell_ui_accessibility_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_ui_accessibility_tests PRIVATE Cell::UI Threads::Threads)
        add_test(NAME cell_ui_accessibility COMMAND cell_ui_accessibility_tests)
        add_executable(cell_ui_accessibility_audit_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_accessibility_audit_tests.cpp")
        target_include_directories(cell_ui_accessibility_audit_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui"
            "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/native_theme_editor")
        target_link_libraries(cell_ui_accessibility_audit_tests PRIVATE Cell::UI)
        add_test(NAME cell_ui_accessibility_audit COMMAND cell_ui_accessibility_audit_tests)
        if(APPLE AND NOT IOS)
            enable_language(OBJCXX)
            add_executable(cell_macos_native_ui_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/macos_native_ui_tests.mm")
            set_source_files_properties("${CELL_FRAMEWORK_SOURCE_ROOT}/tests/macos_native_ui_tests.mm" PROPERTIES COMPILE_FLAGS "-fobjc-arc")
            set_target_properties(cell_macos_native_ui_tests PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
            target_include_directories(cell_macos_native_ui_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
            target_link_libraries(cell_macos_native_ui_tests PRIVATE Cell::UI "-framework Cocoa" "-framework QuartzCore" "-framework Metal")
            add_test(NAME cell_macos_native_ui COMMAND cell_macos_native_ui_tests)
        endif()
    endif()
    if(CELL_SDK_AUDIO_DEVICE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Explicitly run against an owned PulseAudio endpoint; never auto-open
        # an end user's device during the ordinary contract suite.
        add_executable(cell_native_device_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/native_device_tests.cpp")
        target_link_libraries(cell_native_device_tests PRIVATE Cell::AudioDevice)
    endif()
    if(CELL_SDK_UI)
        add_executable(cell_native_control_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/native_control_contract_tests.cpp")
        target_link_libraries(cell_native_control_tests PRIVATE Cell::UI)
        add_test(NAME cell_native_control COMMAND cell_native_control_tests)
    endif()

    add_executable(cell_wave_file_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/wave_file_tests.cpp")
    target_link_libraries(cell_wave_file_tests PRIVATE Cell::AudioFiles)
    add_test(NAME cell_wave_file COMMAND cell_wave_file_tests)
    add_executable(cell_audio_codec_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/audio_codec_tests.cpp")
    target_link_libraries(cell_audio_codec_tests PRIVATE Cell::AudioFiles)
    add_test(NAME cell_audio_codec COMMAND cell_audio_codec_tests)
    set_tests_properties(cell_audio_codec PROPERTIES SKIP_RETURN_CODE 77)
    foreach(component IN ITEMS midi_message smf tci_format wave_export trg pooled_file parameter_hooks daw_latency network_audio)
        add_executable(cell_${component}_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/${component}_tests.cpp")
        target_link_libraries(cell_${component}_tests PRIVATE Cell::Core)
        add_test(NAME cell_${component} COMMAND cell_${component}_tests)
    endforeach()
    add_executable(cell_gog_format_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/gog_format_tests.cpp")
    target_link_libraries(cell_gog_format_tests PRIVATE Cell::Core)
    add_test(NAME cell_gog_format COMMAND cell_gog_format_tests)
    add_executable(cell_file_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/native_file_tests.cpp")
    target_link_libraries(cell_file_tests PRIVATE Cell::Core)
    add_test(NAME cell_file COMMAND cell_file_tests)
    add_executable(cell_uuid_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/uuid_tests.cpp")
    target_link_libraries(cell_uuid_tests PRIVATE Cell::Core)
    add_test(NAME cell_uuid COMMAND cell_uuid_tests)
    add_executable(cell_localization_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/localization_tests.cpp")
    target_link_libraries(cell_localization_tests PRIVATE Cell::Core)
    add_test(NAME cell_localization COMMAND cell_localization_tests)
    add_executable(cell_text_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/text_tests.cpp")
    target_link_libraries(cell_text_tests PRIVATE Cell::Core)
    add_test(NAME cell_text COMMAND cell_text_tests)
    include(CheckCXXCompilerFlag)
    if(MSVC)
        set(CELL_TEXT_LEGACY_UTF8_FLAG "/Zc:char8_t-")
    else()
        set(CELL_TEXT_LEGACY_UTF8_FLAG "-fno-char8_t")
    endif()
    check_cxx_compiler_flag("${CELL_TEXT_LEGACY_UTF8_FLAG}" CELL_TEXT_HAS_LEGACY_UTF8_FLAG)
    if(CELL_TEXT_HAS_LEGACY_UTF8_FLAG)
        add_executable(cell_text_legacy_utf8_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/text_tests.cpp")
        target_link_libraries(cell_text_legacy_utf8_tests PRIVATE Cell::Core)
        target_compile_options(cell_text_legacy_utf8_tests PRIVATE "${CELL_TEXT_LEGACY_UTF8_FLAG}")
        add_test(NAME cell_text_legacy_utf8 COMMAND cell_text_legacy_utf8_tests)
    endif()
    if(CELL_SDK_STATE)
        add_executable(cell_xml_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/xml_tests.cpp")
        target_link_libraries(cell_xml_tests PRIVATE Cell::StateTree)
        add_test(NAME cell_project_xml COMMAND cell_xml_tests)
        add_executable(cell_state_tree_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/state_tree_tests.cpp")
        target_link_libraries(cell_state_tree_tests PRIVATE Cell::StateTree)
        add_test(NAME cell_state_tree COMMAND cell_state_tree_tests)

        set(migration_fixture "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/state_migration_rounding_tests.cpp")
        add_executable(cell_state_migration_rounding_tests "${migration_fixture}")
        target_link_libraries(cell_state_migration_rounding_tests PRIVATE Cell::StateMigration)
        add_test(NAME cell_state_migration_rounding COMMAND cell_state_migration_rounding_tests)

        if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
            # Compile the migration code itself with contraction enabled. Keep
            # the production library and the test runner on their normal flags.
            add_library(cell_state_migration_fma_object OBJECT "${CELL_FRAMEWORK_SOURCE_ROOT}/src/state_migration.cpp")
            target_link_libraries(cell_state_migration_fma_object PRIVATE Cell::LegacyState)
            target_compile_options(cell_state_migration_fma_object PRIVATE -O3 -ffp-contract=fast)
            add_executable(cell_state_migration_fma_tests "${migration_fixture}")
            target_link_libraries(cell_state_migration_fma_tests PRIVATE cell_state_migration_fma_object Cell::LegacyState)
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
                target_compile_options(cell_state_migration_fma_object PRIVATE -mfma)
                target_compile_definitions(cell_state_migration_fma_tests PRIVATE CELL_STATE_MIGRATION_TEST_REQUIRES_FMA=1)
            endif()
            add_test(NAME cell_state_migration_fma COMMAND cell_state_migration_fma_tests)
            set_tests_properties(cell_state_migration_fma PROPERTIES SKIP_RETURN_CODE 77)
        endif()
    endif()
    foreach(component IN ITEMS action_history owned_audio real_fft utility)
        add_executable(cell_${component}_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/${component}_tests.cpp")
        target_link_libraries(cell_${component}_tests PRIVATE Cell::Core)
        add_test(NAME cell_${component} COMMAND cell_${component}_tests)
    endforeach()

    add_executable(cell_dispatch_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/dispatch_tests.cpp")
    target_link_libraries(cell_dispatch_tests PRIVATE Cell::Core)
    add_test(NAME cell_dispatch COMMAND cell_dispatch_tests)

    enable_testing()
    if(CELL_SDK_KSP)
        add_executable(cell_ksp_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ksp_tests.cpp")
        target_link_libraries(cell_ksp_tests PRIVATE Cell::KSP)
        add_test(NAME cell_ksp COMMAND cell_ksp_tests)
        set_tests_properties(cell_ksp PROPERTIES TIMEOUT 30)
    endif()
    add_executable(cell_midi_devices_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/midi_devices_tests.cpp")
    target_link_libraries(cell_midi_devices_tests PRIVATE Cell::Core)
    add_test(NAME cell_midi_devices COMMAND cell_midi_devices_tests)
    add_executable(cell_midi_note_state_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/midi_note_state_tests.cpp")
    target_link_libraries(cell_midi_note_state_tests PRIVATE Cell::Core)
    add_test(NAME cell_midi_note_state COMMAND cell_midi_note_state_tests)
    if(CELL_SDK_ARA_SOURCE)
        add_executable(cell_ara_source_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ara_source_reader_tests.cpp")
        target_link_libraries(cell_ara_source_tests PRIVATE Cell::ARASource)
        add_test(NAME cell_ara_source COMMAND cell_ara_source_tests)
        add_executable(cell_ara_archive_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ara_archive_tests.cpp")
        target_link_libraries(cell_ara_archive_tests PRIVATE Cell::ARASource Cell::Core)
        add_test(NAME cell_ara_archive COMMAND cell_ara_archive_tests)
    endif()
    add_executable(cell_filter_slopes_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/filter_slopes_tests.cpp")
    target_link_libraries(cell_filter_slopes_tests PRIVATE Cell::Core)
    add_test(NAME cell_filter_slopes COMMAND cell_filter_slopes_tests)
    add_executable(cell_tilt_dynamics_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/tilt_dynamics_tests.cpp")
    target_link_libraries(cell_tilt_dynamics_tests PRIVATE Cell::Core)
    add_test(NAME cell_tilt_dynamics COMMAND cell_tilt_dynamics_tests)
    add_executable(cell_scroll_viewport_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/scroll_viewport_tests.cpp")
    target_link_libraries(cell_scroll_viewport_tests PRIVATE Cell::Core)
    add_test(NAME cell_scroll_viewport COMMAND cell_scroll_viewport_tests)
    add_executable(cell_pitch_detection_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/pitch_detection_tests.cpp")
    target_link_libraries(cell_pitch_detection_tests PRIVATE Cell::Core)
    add_test(NAME cell_pitch_detection COMMAND cell_pitch_detection_tests)
    add_executable(cell_pitch_shift_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/pitch_shift_tests.cpp")
    target_link_libraries(cell_pitch_shift_tests PRIVATE Cell::Core)
    add_test(NAME cell_pitch_shift COMMAND cell_pitch_shift_tests)
    add_executable(cell_midi_delivery_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/midi_delivery_tests.cpp")
    target_link_libraries(cell_midi_delivery_tests PRIVATE Cell::Core)
    add_test(NAME cell_midi_delivery COMMAND cell_midi_delivery_tests)
    if(TARGET cell_android_expression_tests)
        add_test(NAME cell_android_expression COMMAND cell_android_expression_tests)
    endif()
    add_executable(cell_midi_control_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/midi_control_tests.cpp")
    target_link_libraries(cell_midi_control_tests PRIVATE Cell::Core)
    add_test(NAME cell_midi_control COMMAND cell_midi_control_tests)
    add_executable(cell_midi_tools_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/midi_tools_tests.cpp")
    target_link_libraries(cell_midi_tools_tests PRIVATE Cell::Core)
    add_test(NAME cell_midi_tools COMMAND cell_midi_tools_tests)
    add_executable(cell_compiler_contract_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/compiler_contract_tests.cpp")
    target_link_libraries(cell_compiler_contract_tests PRIVATE Cell::Core)
    add_test(NAME cell_compiler_contract COMMAND cell_compiler_contract_tests)
    add_executable(cell_read_ahead_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/read_ahead_tests.cpp")
    target_link_libraries(cell_read_ahead_tests PRIVATE Cell::Core)
    add_test(NAME cell_read_ahead COMMAND cell_read_ahead_tests)
    add_executable(cell_latest_exchange_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/latest_exchange_tests.cpp")
    add_executable(cell_callback_gate_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/callback_gate_tests.cpp")
    target_link_libraries(cell_callback_gate_tests PRIVATE Cell::Core)
    add_test(NAME cell_callback_gate COMMAND cell_callback_gate_tests)
    target_link_libraries(cell_latest_exchange_tests PRIVATE Cell::Core)
    add_test(NAME cell_latest_exchange COMMAND cell_latest_exchange_tests)
    if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows|Darwin)$")
        add_executable(cell_session_link_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/session_link_tests.cpp")
        target_link_libraries(cell_session_link_tests PRIVATE Cell::Core)
        add_test(NAME cell_session_link COMMAND cell_session_link_tests)
        set_tests_properties(cell_session_link PROPERTIES TIMEOUT 15)
    endif()
    add_executable(cell_fxp_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/fxp_tests.cpp")
    target_link_libraries(cell_fxp_tests PRIVATE Cell::Core)
    add_test(NAME cell_fxp COMMAND cell_fxp_tests)
    foreach(component IN ITEMS wavetable_synthesis physical_percussion resonance_mask analysis_lease convolution convolution_pair)
        add_executable(cell_${component}_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/${component}_tests.cpp")
        target_link_libraries(cell_${component}_tests PRIVATE Cell::Core)
        add_test(NAME cell_${component} COMMAND cell_${component}_tests)
    endforeach()
    target_link_libraries(cell_analysis_lease_tests PRIVATE Threads::Threads)
    foreach(variant IN ITEMS native portable)
        add_executable(cell_joining_thread_${variant}_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/joining_thread_tests.cpp")
        target_link_libraries(cell_joining_thread_${variant}_tests PRIVATE Cell::Core)
        if(variant STREQUAL "portable")
            target_compile_definitions(cell_joining_thread_${variant}_tests PRIVATE CELL_FORCE_PORTABLE_JOINING_THREAD=1)
        endif()
        add_test(NAME cell_joining_thread_${variant} COMMAND cell_joining_thread_${variant}_tests)
        set_tests_properties(cell_joining_thread_${variant} PROPERTIES TIMEOUT 15)
    endforeach()
    add_executable(cell_latest_prepared_exchange_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/latest_prepared_exchange_tests.cpp")
    target_link_libraries(cell_latest_prepared_exchange_tests PRIVATE Cell::Core Threads::Threads)
    add_test(NAME cell_latest_prepared_exchange COMMAND cell_latest_prepared_exchange_tests)
    set_tests_properties(cell_latest_prepared_exchange PROPERTIES TIMEOUT 90)
    add_executable(cell_json_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/json_tests.cpp")
    target_link_libraries(cell_json_tests PRIVATE Cell::Core)
    add_test(NAME cell_json COMMAND cell_json_tests)
    add_executable(cell_integer_decimal_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/integer_decimal_tests.cpp")
    target_link_libraries(cell_integer_decimal_tests PRIVATE Cell::Core)
    add_test(NAME cell_integer_decimal COMMAND cell_integer_decimal_tests)
    add_executable(cell_service_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/service_tests.cpp")
    target_link_libraries(cell_service_tests PRIVATE Cell::Core Threads::Threads)
    add_test(NAME cell_services COMMAND cell_service_tests)
    set_tests_properties(cell_services PROPERTIES TIMEOUT 60)
    add_executable(cell_prepared_exchange_transition_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/prepared_exchange_transition_tests.cpp")
    target_link_libraries(cell_prepared_exchange_transition_tests PRIVATE Cell::Core Threads::Threads)
    add_test(NAME cell_prepared_exchange_transitions COMMAND cell_prepared_exchange_transition_tests)
    set_tests_properties(cell_prepared_exchange_transitions PROPERTIES TIMEOUT 180)
    add_executable(cell_product_query_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/product_query_tests.cpp")
    target_link_libraries(cell_product_query_tests PRIVATE Cell::Core)
    add_test(NAME cell_product_queries COMMAND cell_product_query_tests)
    add_executable(cell_interaction_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/interaction_tests.cpp")
    target_link_libraries(cell_interaction_tests PRIVATE Cell::Core Threads::Threads)
    add_test(NAME cell_interactions COMMAND cell_interaction_tests)
    add_executable(cell_wrapper_runtime_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/wrapper_runtime_tests.cpp")
    target_link_libraries(cell_wrapper_runtime_tests PRIVATE Cell::Wrappers)
    add_test(NAME cell_wrapper_runtime COMMAND cell_wrapper_runtime_tests)
    add_executable(cell_portable_graph_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/portable_graph_tests.cpp")
    target_link_libraries(cell_portable_graph_tests PRIVATE Cell::DSP)
    add_test(NAME cell_portable_graph COMMAND cell_portable_graph_tests)
    add_executable(cell_graph_workers_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/graph_workers_tests.cpp")
    target_link_libraries(cell_graph_workers_tests PRIVATE Cell::DSP)
    add_test(NAME cell_graph_workers COMMAND cell_graph_workers_tests)
    set_tests_properties(cell_graph_workers PROPERTIES TIMEOUT 60)
    add_executable(cell_musical_timeline_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/musical_timeline_tests.cpp")
    target_link_libraries(cell_musical_timeline_tests PRIVATE Cell::AudioFiles)
    add_test(NAME cell_musical_timeline COMMAND cell_musical_timeline_tests
        "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/portable_graph/musical-timeline.json")
    add_executable(cell_graph_project_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/graph_project_tests.cpp")
    target_link_libraries(cell_graph_project_tests PRIVATE Cell::AudioFiles)
    add_test(NAME cell_graph_project COMMAND cell_graph_project_tests)
    add_executable(cell_parameter_timeline_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/parameter_timeline_tests.cpp")
    target_link_libraries(cell_parameter_timeline_tests PRIVATE Cell::Wrappers)
    add_test(NAME cell_parameter_timeline COMMAND cell_parameter_timeline_tests)
    if(CELL_SDK_UI)
        add_executable(cell_font_roles_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/font_roles_tests.cpp")
        target_link_libraries(cell_font_roles_tests PRIVATE Cell::UI)
        add_test(NAME cell_font_roles COMMAND cell_font_roles_tests)
        add_executable(cell_timeline_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/timeline_tests.cpp")
        target_link_libraries(cell_timeline_tests PRIVATE Cell::UI)
        add_test(NAME cell_timeline COMMAND cell_timeline_tests)
        add_executable(cell_widget_drawing_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/widget_drawing_tests.cpp")
        target_link_libraries(cell_widget_drawing_tests PRIVATE Cell::UI)
        add_test(NAME cell_widget_drawing COMMAND cell_widget_drawing_tests)
        add_executable(cell_widget_controls_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/widget_controls_tests.cpp")
        target_link_libraries(cell_widget_controls_tests PRIVATE Cell::UI)
        add_test(NAME cell_widget_controls COMMAND cell_widget_controls_tests)
        add_executable(cell_widget_navigation_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/widget_navigation_tests.cpp")
        target_link_libraries(cell_widget_navigation_tests PRIVATE Cell::UI)
        add_test(NAME cell_widget_navigation COMMAND cell_widget_navigation_tests)
        add_executable(cell_widget_accessibility_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/widget_accessibility_tests.cpp")
        target_include_directories(cell_widget_accessibility_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_widget_accessibility_tests PRIVATE Cell::UI)
        add_test(NAME cell_widget_accessibility COMMAND cell_widget_accessibility_tests)
        add_executable(cell_system_accessibility_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/system_accessibility_tests.cpp")
        target_include_directories(cell_system_accessibility_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/ui")
        target_link_libraries(cell_system_accessibility_tests PRIVATE Cell::UI)
        add_test(NAME cell_system_accessibility COMMAND cell_system_accessibility_tests)
        if(UNIX AND NOT APPLE)
            add_executable(cell_x11_visual_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/x11_visual_tests.cpp")
            target_link_libraries(cell_x11_visual_tests PRIVATE Cell::UI X11::X11)
            add_test(NAME cell_x11_visual COMMAND cell_x11_visual_tests)
            add_executable(cell_widget_window_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/widget_window_tests.cpp")
            target_link_libraries(cell_widget_window_tests PRIVATE Cell::UI)
            target_include_directories(cell_widget_window_tests PRIVATE ${X11_INCLUDE_DIR})
            add_test(NAME cell_widget_window COMMAND cell_widget_window_tests)
        endif()
        add_executable(cell_file_dialog_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/file_dialog_tests.cpp")
        target_link_libraries(cell_file_dialog_tests PRIVATE Cell::UI)
        add_test(NAME cell_file_dialog COMMAND cell_file_dialog_tests)
        add_executable(cell_instrument_controller_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/instrument_controller_tests.cpp")
        target_link_libraries(cell_instrument_controller_tests PRIVATE Cell::UI)
        add_test(NAME cell_instrument_controller COMMAND cell_instrument_controller_tests)
        add_executable(cell_ui_scaling_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_scaling_tests.cpp")
        target_link_libraries(cell_ui_scaling_tests PRIVATE Cell::UI)
        add_test(NAME cell_ui_scaling COMMAND cell_ui_scaling_tests)
        if(UNIX AND NOT APPLE)
            target_link_libraries(cell_ui_scaling_tests PRIVATE X11::X11)
            target_compile_definitions(cell_ui_scaling_tests PRIVATE CELL_SCALING_X11=1)
            add_test(NAME cell_ui_scaling_native COMMAND cell_ui_scaling_tests --native)
        endif()
        add_executable(cell_ui_components_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_components_tests.cpp")
        target_link_libraries(cell_ui_components_tests PRIVATE Cell::UI)
        add_test(NAME cell_ui_components COMMAND cell_ui_components_tests)
        add_executable(cell_ui_skin_scene_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_skin_scene_tests.cpp")
        target_link_libraries(cell_ui_skin_scene_tests PRIVATE Cell::UI)
        add_test(NAME cell_ui_skin_scene COMMAND cell_ui_skin_scene_tests)
        add_executable(cell_ui_theme_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/ui_theme_tests.cpp")
        target_link_libraries(cell_ui_theme_tests PRIVATE Cell::UI)
        add_test(NAME cell_ui_theme_system COMMAND cell_ui_theme_tests "${CMAKE_CURRENT_BINARY_DIR}/theme-test-data")
        set_tests_properties(cell_ui_theme_system PROPERTIES TIMEOUT 90)
    endif()
    if(TARGET cell_web_bridge_example)
        add_test(NAME cell_web_bridge_example COMMAND cell_web_bridge_example)
    endif()
    foreach(format IN ITEMS LV2 LADSPA DSSI)
        if(TARGET CellGain_${format})
            string(TOLOWER "${format}" format_name)
            set(host "cell_${format_name}_host")
            add_executable(${host} "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/legacy_effect_host.cpp")
            target_link_libraries(${host} PRIVATE Cell::Core ${CMAKE_DL_LIBS})
            if(format STREQUAL "LV2")
                target_compile_definitions(${host} PRIVATE CELL_TEST_LV2=1 CELL_TEST_DSSI=0)
                target_include_directories(${host} PRIVATE "${CELL_GAIN_LV2_SDK}/include")
            else()
                target_compile_definitions(${host} PRIVATE CELL_TEST_LV2=0 "CELL_TEST_DSSI=$<STREQUAL:${format},DSSI>")
                target_include_directories(${host} PRIVATE "${CELL_GAIN_LADSPA_INCLUDE_DIR}")
            endif()
            add_test(NAME ${host} COMMAND ${host} "$<TARGET_FILE:CellGain_${format}>")
        endif()
    endforeach()
    if(TARGET cell_sdk_gain_smoke)
        add_test(NAME cell_sdk_gain_smoke COMMAND cell_sdk_gain_smoke)
    endif()
    # DSP hot reload: the same module source built as three libraries.
    foreach(variant IN ITEMS half quarter bad)
        add_library(cell_hot_module_${variant} MODULE "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/hot_reload_module.cpp")
        target_link_libraries(cell_hot_module_${variant} PRIVATE Cell::Core)
        set_target_properties(cell_hot_module_${variant} PROPERTIES PREFIX "" OUTPUT_NAME "hot_dsp_${variant}" CXX_VISIBILITY_PRESET hidden)
    endforeach()
    target_compile_definitions(cell_hot_module_half PRIVATE HOT_GAIN=0.5)
    target_compile_definitions(cell_hot_module_quarter PRIVATE HOT_GAIN=0.25)
    target_compile_definitions(cell_hot_module_bad PRIVATE HOT_GAIN=1 HOT_BAD_ABI=1)
    add_executable(cell_hot_reload_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/hot_reload_tests.cpp")
    target_link_libraries(cell_hot_reload_tests PRIVATE Cell::Core Threads::Threads)
    add_dependencies(cell_hot_reload_tests cell_hot_module_half cell_hot_module_quarter cell_hot_module_bad)
    add_test(NAME cell_hot_reload COMMAND cell_hot_reload_tests "$<TARGET_FILE:cell_hot_module_half>" "$<TARGET_FILE:cell_hot_module_quarter>"
        "$<TARGET_FILE:cell_hot_module_bad>" "${CELL_FRAMEWORK_SOURCE_ROOT}/README.md")
    add_executable(cell_licensing_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/licensing_tests.cpp")
    target_include_directories(cell_licensing_tests PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/licensing")
    target_link_libraries(cell_licensing_tests PRIVATE Cell::Licensing)
    add_test(NAME cell_licensing COMMAND cell_licensing_tests)
    add_executable(cell_loudness_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/loudness_tests.cpp")
    target_link_libraries(cell_loudness_tests PRIVATE Cell::DSP)
    add_test(NAME cell_loudness COMMAND cell_loudness_tests)
    # Plug-in hosting: a CLAP plug-in built from the gain example (with its
    # native editor when the UI is built), loaded by Cell::Hosting.
    add_library(cell_host_test_gain STATIC "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/processor.cpp")
    set_target_properties(cell_host_test_gain PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(cell_host_test_gain PUBLIC "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain")
    target_link_libraries(cell_host_test_gain PUBLIC Cell::DSP)
    set(host_test_ui)
    if(CELL_SDK_UI)
        target_sources(cell_host_test_gain PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/editor.cpp")
        target_link_libraries(cell_host_test_gain PUBLIC Cell::UI)
        set(host_test_ui UI)
    endif()
    cell_add_clap_plugin(cell_host_test_gain_clap ${host_test_ui} PROCESSOR cell_host_test_gain ID org.cell.tests.host-gain NAME "Cell Host Gain")
    add_executable(cell_plugin_host_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/plugin_host_tests.cpp")
    target_link_libraries(cell_plugin_host_tests PRIVATE Cell::Hosting Threads::Threads)
    if(CELL_SDK_UI AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(cell_plugin_host_tests PRIVATE X11::X11)
        target_compile_definitions(cell_plugin_host_tests PRIVATE CELL_TEST_X11_EDITOR=1)
    endif()
    add_dependencies(cell_plugin_host_tests cell_host_test_gain_clap)
    get_target_property(host_test_plugin cell_host_test_gain_clap CELL_CLAP_PACKAGE_PATH)
    add_test(NAME cell_plugin_host COMMAND cell_plugin_host_tests "${host_test_plugin}")
    set_tests_properties(cell_plugin_host PROPERTIES RESOURCE_LOCK cell_native_display)
    if(TARGET CellGain_AAX)
        add_executable(cell_aax_link_host "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/sdk_aax_link_consumer/host.cpp")
        target_include_directories(cell_aax_link_host PRIVATE "${CELL_GAIN_AAX_SDK}/Interfaces/ACF")
        target_link_libraries(cell_aax_link_host PRIVATE Cell::Core ${CMAKE_DL_LIBS})
        add_dependencies(cell_aax_link_host CellGain_AAX)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/aax-module-$<CONFIG>.txt"
            CONTENT "$<TARGET_FILE:CellGain_AAX>\n")
        add_test(NAME cell_aax_exports COMMAND cell_aax_link_host "$<TARGET_FILE:CellGain_AAX>")
        add_dependencies(cell_aax_link_host CellGain_AAX_Test)
        add_test(NAME cell_aax_runtime
            COMMAND cell_aax_link_host "$<TARGET_FILE:CellGain_AAX_Test>" --exercise)
    endif()
    if(TARGET CellGain_VST2)
        add_executable(cell_vst2_host "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/vst2_host.cpp")
        if(CELL_GAIN_VST2_EXPERIMENTAL)
            target_compile_definitions(cell_vst2_host PRIVATE CELL_VST2_EXPERIMENTAL_ABI=1)
            target_include_directories(cell_vst2_host PRIVATE "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats")
        else()
            target_include_directories(cell_vst2_host PRIVATE "${CELL_GAIN_VST2_SDK}")
        endif()
        target_link_libraries(cell_vst2_host PRIVATE Cell::Core ${CMAKE_DL_LIBS})
        if(APPLE)
            target_link_libraries(cell_vst2_host PRIVATE "-framework CoreFoundation")
            add_test(NAME cell_vst2_host COMMAND cell_vst2_host "$<TARGET_BUNDLE_DIR:CellGain_VST2>")
            file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cell-vst2-bundle-$<CONFIG>.txt"
                CONTENT "$<TARGET_BUNDLE_DIR:CellGain_VST2>\n$<TARGET_FILE:CellGain_VST2>\n")
        else()
            add_test(NAME cell_vst2_host COMMAND cell_vst2_host "$<TARGET_FILE:CellGain_VST2>")
        endif()
    endif()
    add_executable(cell_sample_clock_tests "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/sample_clock_tests.cpp")
    target_link_libraries(cell_sample_clock_tests PRIVATE Cell::Core)
    add_test(NAME cell_sample_clock COMMAND cell_sample_clock_tests)
    file(GLOB_RECURSE public_headers CONFIGURE_DEPENDS "${CELL_FRAMEWORK_SOURCE_ROOT}/include/cell/*.hpp")
    set(header_units)
    foreach(header IN LISTS public_headers)
        file(RELATIVE_PATH name "${CELL_FRAMEWORK_SOURCE_ROOT}/include/cell" "${header}")
        if(name STREQUAL "studio_dsp.hpp" OR (name MATCHES "^ara/" AND NOT CELL_SDK_ARA_SOURCE))
            continue()
        endif()
        if(name STREQUAL "reaper_project.hpp")
            # The optional host bridge uses official VST3 interface types.
            # Core header checks must also work without that external SDK.
            if(CELL_GAIN_VST3_SDK)
                set(unit "${CMAKE_CURRENT_BINARY_DIR}/header-checks/${name}.cpp")
                file(GENERATE OUTPUT "${unit}" CONTENT "#include <cell/${name}>\n")
                add_library(cell_reaper_public_header_check OBJECT "${unit}")
                target_link_libraries(cell_reaper_public_header_check PRIVATE Cell::Core)
                target_include_directories(cell_reaper_public_header_check PRIVATE "${CELL_GAIN_VST3_SDK}")
            endif()
            continue()
        endif()
        set(unit "${CMAKE_CURRENT_BINARY_DIR}/header-checks/${name}.cpp")
        file(GENERATE OUTPUT "${unit}" CONTENT "#include <cell/${name}>\n")
        list(APPEND header_units "${unit}")
    endforeach()
    add_library(cell_public_header_checks OBJECT ${header_units})
    target_link_libraries(cell_public_header_checks PRIVATE Cell::Core)
    if(CELL_SDK_ARA_SOURCE)
        target_link_libraries(cell_public_header_checks PRIVATE Cell::ARASource)
    endif()
    # Tests that map native windows on one shared display read pixels back
    # from the screen; running two at once lets one window cover another.
    foreach(display_test cell_native_x11_window cell_x11_visual cell_widget_window cell_ui_scaling_native
            cell_ui_presentation cell_atspi cell_windows_surface_presentation cell_windows_accessibility cell_macos_native_ui)
        if(TEST ${display_test})
            set_tests_properties(${display_test} PROPERTIES RESOURCE_LOCK cell_native_display)
        endif()
    endforeach()
endif()

set(CELL_SDK_CMAKE_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/Cell")
set(CELL_SDK_ADAPTER_DIR "${CMAKE_INSTALL_DATADIR}/cell/adapters")
configure_package_config_file("${CMAKE_CURRENT_LIST_DIR}/cmake/CellConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/CellConfig.cmake" INSTALL_DESTINATION "${CELL_SDK_CMAKE_DIR}"
    PATH_VARS CELL_SDK_ADAPTER_DIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/CellConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY SameMinorVersion)
install(TARGETS ${CELL_SDK_EXPORTS} EXPORT CellTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(EXPORT CellTargets NAMESPACE Cell:: DESTINATION "${CELL_SDK_CMAKE_DIR}")
install(DIRECTORY "${CELL_FRAMEWORK_SOURCE_ROOT}/include/cell" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    FILES_MATCHING PATTERN "*.hpp" PATTERN "studio_dsp.hpp" EXCLUDE)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/CellConfig.cmake" "${CMAKE_CURRENT_BINARY_DIR}/CellConfigVersion.cmake"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellAddPlugin.cmake"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/embed_resource.py"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/embed_jsfx.py"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/embed_lua.py"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellWindowsVersion.cmake"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellWindowsVersion.rc.in"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellCompilerContract.cmake" DESTINATION "${CELL_SDK_CMAKE_DIR}")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/macos.cmake"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/macos-zig.cmake"
    DESTINATION "${CELL_SDK_CMAKE_DIR}/toolchains")
install(DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/vst3-macos"
    DESTINATION "${CELL_SDK_CMAKE_DIR}/toolchains")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/cmake/CellAAXInfo.plist.in"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellAUInfo.plist.in"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellPluginBundleInfo.plist.in"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellAUv3Info.plist.in"
    "${CMAKE_CURRENT_LIST_DIR}/cmake/CellAUv3MacSandbox.entitlements" DESTINATION "${CELL_SDK_CMAKE_DIR}")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/clap.cpp" "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/vst3.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/clap_trace.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/clap_trace_capture.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/clap_designer_live.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/webview2_plugin.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/cocoa_web_editor.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/vst2.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/jsfx.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/vst2_abi.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/aax.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/au.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/au_editor.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/au_editor.mm"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/auv3.mm"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/android_designer.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/auv3_editor.mm"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/auv3_automation.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/auv3_layouts.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/lv2.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/lv2_ui.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/lv2_programs.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/audio_effect.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/ladspa.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/src/formats/reaper_project.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/release_vst3.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/allocation_watch.hpp"
    DESTINATION "${CELL_SDK_ADAPTER_DIR}")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/LICENSE" "${CMAKE_CURRENT_LIST_DIR}/THIRD_PARTY_NOTICES.md"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/licenses/Blend2D.txt" "${CELL_FRAMEWORK_SOURCE_ROOT}/licenses/CLAP.txt"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/licenses/miniaudio.txt"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/licenses/VST3.txt" "${CELL_FRAMEWORK_SOURCE_ROOT}/assets/OFL.txt"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/assets/DejaVu-LICENSE.txt"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/assets/SpaceGrotesk-OFL.txt" "${CELL_FRAMEWORK_SOURCE_ROOT}/assets/Rajdhani-OFL.txt"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/licenses/UNICODE-LICENSE.txt" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/licenses")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/assets/BRAND-FONTS.json" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/third_party/sndfile/COPYING" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/licenses" RENAME libsndfile-LGPL-2.1.txt)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/README.md" "${CMAKE_CURRENT_LIST_DIR}/FEATURES.md"
    "${CMAKE_CURRENT_LIST_DIR}/IMPLEMENTATIONS.md" "${CMAKE_CURRENT_LIST_DIR}/FRAMEWORK-COMPARISON.md"
    "${CMAKE_CURRENT_LIST_DIR}/WEBVIEW.md" "${CMAKE_CURRENT_LIST_DIR}/GRAPHICS-EFFECTS.md" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/AUTOMATION.md" "${CMAKE_CURRENT_LIST_DIR}/AUDIO-FILES.md" "${CMAKE_CURRENT_LIST_DIR}/ARA-SOURCES.md" "${CMAKE_CURRENT_LIST_DIR}/TRG-FORMAT.md" "${CMAKE_CURRENT_LIST_DIR}/POOLED-READS.md" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/FONTS-AND-LOCALIZATION.md" "${CMAKE_CURRENT_LIST_DIR}/FILES-AND-STREAMS.md" "${CMAKE_CURRENT_LIST_DIR}/MIDI-OUTPUT.md" "${CMAKE_CURRENT_LIST_DIR}/MIDI-FILES.md" "${CMAKE_CURRENT_LIST_DIR}/PROJECT-STATE.md"
    "${CMAKE_CURRENT_LIST_DIR}/GOG-FORMAT.md" "${CMAKE_CURRENT_LIST_DIR}/TCI-FORMAT.md"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs")

if(CELL_SDK_UI)
    install(FILES
        "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/native_theme_editor/CMakeLists.txt"
        "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/native_theme_editor/main.cpp"
        "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/native_theme_editor/theme_editor_integration.hpp"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/examples/native_theme_editor")
endif()

file(GLOB CELL_SDK_GUIDES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/*.md")
install(FILES ${CELL_SDK_GUIDES} DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/schemas/cell.ui-theme-pack.v1.schema.json"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs/schemas")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/PORTABLE-GRAPH.md" "${CMAKE_CURRENT_LIST_DIR}/AAX.md" "${CMAKE_CURRENT_LIST_DIR}/LEGACY-EFFECTS.md" "${CMAKE_CURRENT_LIST_DIR}/ANDROID.md" "${CMAKE_CURRENT_LIST_DIR}/NETWORK-AUDIO.md" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs")

set(CELL_CLI_TEMPLATE_DIR "${CMAKE_INSTALL_DATADIR}/cell/project")
get_filename_component(cell_cli_template_full "${CELL_CLI_TEMPLATE_DIR}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
file(RELATIVE_PATH CELL_CLI_TEMPLATE_RELATIVE "${CMAKE_INSTALL_FULL_BINDIR}" "${cell_cli_template_full}")
file(RELATIVE_PATH CELL_CLI_SDK_RELATIVE "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_PREFIX}")
if(CELL_SDK_MACOS_SOURCE_ARCHIVE)
    if(NOT EXISTS "${CELL_SDK_MACOS_SOURCE_ARCHIVE}" OR IS_DIRECTORY "${CELL_SDK_MACOS_SOURCE_ARCHIVE}")
        message(FATAL_ERROR "CELL_SDK_MACOS_SOURCE_ARCHIVE must name a locally available Cell source ZIP")
    endif()
    install(FILES "${CELL_SDK_MACOS_SOURCE_ARCHIVE}" DESTINATION "${CMAKE_INSTALL_DATADIR}/cell"
        RENAME macos-source.zip)
endif()
configure_file("${CELL_FRAMEWORK_SOURCE_ROOT}/tools/cell_release.py"
    "${CMAKE_CURRENT_BINARY_DIR}/cell_release.py" COPYONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cell_release.py" "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/cell_macos.py"
    DESTINATION "${CMAKE_INSTALL_BINDIR}")
configure_file("${CELL_FRAMEWORK_SOURCE_ROOT}/tools/cell.py" "${CMAKE_CURRENT_BINARY_DIR}/cell.py" @ONLY)
if(WIN32)
    install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/cell.py" "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/cell.cmd"
        DESTINATION "${CMAKE_INSTALL_BINDIR}")
else()
    install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/cell.py" DESTINATION "${CMAKE_INSTALL_BINDIR}" RENAME cell)
endif()
install(FILES
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/CMakeLists.txt.in"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/render.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/README.md"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/github-ci.yml"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/parameter_identity.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/parameter-ids.tsv"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/check_au_bundle.py"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/allocation_watch.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/legacy_effect_host.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/au_gain_host.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/tests/au_cocoa_editor.mm"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/gain.hpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/gain.lv2.ttl"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/processor.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/main.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_gain/editor.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/LICENSE" "${CMAKE_CURRENT_LIST_DIR}/THIRD_PARTY_NOTICES.md"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/auv3_gain/main.mm"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}" RENAME auv3_app.mm)
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/auv3_gain/Info.plist.in"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}" RENAME auv3-app.plist.in)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/cmake/CellAUv3MacSandbox.entitlements"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}" RENAME auv3-app.entitlements)
set(android_template_source "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/android_designer")
install(FILES "${android_template_source}/build.gradle" "${android_template_source}/settings.gradle"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}/android")
install(DIRECTORY "${android_template_source}/src/main/" DESTINATION "${CELL_CLI_TEMPLATE_DIR}/android/src/main"
    FILES_MATCHING PATTERN "AndroidManifest.xml" PATTERN "*.java")
set(android_default_editor "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/auv3_gain")
install(FILES "${android_default_editor}/Cell Gain Editor.html" "${android_default_editor}/cell-ui-bindings.hpp"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}/android/default-editor")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/PROJECT-GENERATOR.md" "${CMAKE_CURRENT_LIST_DIR}/SESSION-COMPATIBILITY.md"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/cell/docs")
install(DIRECTORY "${CELL_FRAMEWORK_SOURCE_ROOT}/third_party/clap/"
    DESTINATION "${CELL_SDK_ADAPTER_DIR}/clap-sdk")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_instrument/processor.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_instrument/main.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_instrument/parameter-ids.tsv"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}/instrument")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/clap_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/vst3_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/native_editor.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/native_check.cpp"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/layout.json"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/cell-plugin-editor.html"
    "${CELL_FRAMEWORK_SOURCE_ROOT}/examples/sdk_banked/cell-ui-bindings.hpp"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}/banked")
install(FILES "${CELL_FRAMEWORK_SOURCE_ROOT}/tools/project/open-in-reaper.lua"
    DESTINATION "${CELL_CLI_TEMPLATE_DIR}")
