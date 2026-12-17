# The packet ABI lets existing macOS MIDI 1.0 consumers retain their byte parser
# and endpoint behavior when Apple SDK headers are unavailable on the build host.
function(cell_add_core_midi_packets)
    set(toolchains "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/toolchains")
    set(installed "${CMAKE_INSTALL_LIBDIR}/cmake/Cell/toolchains")
    add_library(cell_core_midi_packets INTERFACE)
    add_library(Cell::CoreMidiPackets ALIAS cell_core_midi_packets)
    set_target_properties(cell_core_midi_packets PROPERTIES EXPORT_NAME CoreMidiPackets)
    target_compile_definitions(cell_core_midi_packets INTERFACE CELL_MACOS_MIDI_PACKETS=1)
    target_include_directories(cell_core_midi_packets INTERFACE
        "$<BUILD_INTERFACE:${toolchains}/macos-midi>"
        "$<BUILD_INTERFACE:${toolchains}/vst3-macos>"
        "$<INSTALL_INTERFACE:${installed}/macos-midi>"
        "$<INSTALL_INTERFACE:${installed}/vst3-macos>")
    target_link_libraries(cell_core_midi_packets INTERFACE
        "$<BUILD_INTERFACE:${toolchains}/macos-midi/CoreMIDI.tbd>"
        "$<BUILD_INTERFACE:${toolchains}/vst3-macos/CoreFoundation.tbd>"
        "$<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${installed}/macos-midi/CoreMIDI.tbd>"
        "$<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${installed}/vst3-macos/CoreFoundation.tbd>")
endfunction()
