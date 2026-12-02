# Use the active Xcode or Command Line Tools installation on a Mac.
if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR "The Cell macOS toolchain requires a macOS build host with Xcode")
endif()

if(NOT DEFINED CMAKE_OSX_SYSROOT)
    execute_process(COMMAND xcrun --sdk macosx --show-sdk-path
        RESULT_VARIABLE sdk_status OUTPUT_VARIABLE macos_sdk OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT sdk_status STREQUAL "0" OR NOT IS_DIRECTORY "${macos_sdk}")
        message(FATAL_ERROR "Select an Xcode installation with a macOS SDK using DEVELOPER_DIR or xcode-select")
    endif()
    set(CMAKE_OSX_SYSROOT "${macos_sdk}" CACHE PATH "macOS SDK")
endif()

if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS version")
endif()
