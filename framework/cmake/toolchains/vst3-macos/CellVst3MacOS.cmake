# Compile the VST3 SDK sources used by Cell's plug-in adapter.
# The SDK is supplied by the consumer. Its native build supplies hosted tools
# such as validator and moduleinfotool.
function(_cell_vst3_macos_sdk root)
    if(NOT EXISTS "${root}/LICENSE.txt" OR NOT EXISTS "${root}/public.sdk/source/main/macmain.cpp")
        message(FATAL_ERROR "Supply the official MIT-licensed VST3 SDK with its submodules (tested with 3.8.1)")
    endif()
    add_library(cell_vst3_macos_sdk STATIC
        "${root}/base/source/baseiids.cpp"
        "${root}/base/source/fobject.cpp"
        "${root}/base/source/fstring.cpp"
        "${root}/base/source/timer.cpp"
        "${root}/base/source/updatehandler.cpp"
        "${root}/base/thread/source/flock.cpp"
        "${root}/pluginterfaces/base/coreiids.cpp"
        "${root}/pluginterfaces/base/funknown.cpp"
        "${root}/pluginterfaces/base/ustring.cpp"
        "${root}/public.sdk/source/common/commoniids.cpp"
        "${root}/public.sdk/source/common/pluginview.cpp"
        "${root}/public.sdk/source/main/pluginfactory.cpp"
        "${root}/public.sdk/source/vst/vstaudioeffect.cpp"
        "${root}/public.sdk/source/vst/vstbus.cpp"
        "${root}/public.sdk/source/vst/vstcomponent.cpp"
        "${root}/public.sdk/source/vst/vstcomponentbase.cpp"
        "${root}/public.sdk/source/vst/vsteditcontroller.cpp"
        "${root}/public.sdk/source/vst/vstinitiids.cpp"
        "${root}/public.sdk/source/vst/vstparameters.cpp")
    target_include_directories(cell_vst3_macos_sdk PUBLIC "${root}" PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_compile_features(cell_vst3_macos_sdk PUBLIC cxx_std_17)
    target_compile_definitions(cell_vst3_macos_sdk PRIVATE SMTG_USE_STDATOMIC_H=1 RELEASE=1)
    target_link_libraries(cell_vst3_macos_sdk PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/CoreFoundation.tbd")
    set_target_properties(cell_vst3_macos_sdk PROPERTIES
        POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    set_property(TARGET cell_vst3_macos_sdk PROPERTY CELL_VST3_SDK_ROOT "${root}")
endfunction()
