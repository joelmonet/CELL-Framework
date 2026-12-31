# Headless macOS targets built with Zig's Darwin toolchain.
set(CMAKE_SYSTEM_NAME Darwin)

set(CELL_MACOS_ARCH "arm64" CACHE STRING "macOS target architecture")
set(CELL_MACOS_MIN_VERSION "15.0" CACHE STRING "Minimum macOS version")
find_program(CELL_ZIG_EXECUTABLE NAMES zig REQUIRED)
if(CELL_MACOS_ARCH STREQUAL "arm64")
    set(zig_arch aarch64)
elseif(CELL_MACOS_ARCH STREQUAL "x86_64")
    set(zig_arch x86_64)
else()
    message(FATAL_ERROR "CELL_MACOS_ARCH must be arm64 or x86_64. Build each slice separately.")
endif()
if(NOT CELL_MACOS_MIN_VERSION MATCHES "^[0-9]+\\.[0-9]+(\\.[0-9]+)?$")
    message(FATAL_ERROR "CELL_MACOS_MIN_VERSION must be a dotted macOS version")
endif()

set(CELL_MACOS_ZIG ON CACHE INTERNAL "Build macOS with Zig")
set(CMAKE_SYSTEM_PROCESSOR "${CELL_MACOS_ARCH}")
# An empty sysroot lets the Zig compiler use its own Darwin headers and stubs.
set(CMAKE_OSX_SYSROOT "" CACHE STRING "Darwin interfaces supplied by Zig" FORCE)
set(CMAKE_OSX_DEPLOYMENT_TARGET "" CACHE STRING "Deployment target encoded in Zig's target" FORCE)
set(CMAKE_C_COMPILER "${CELL_ZIG_EXECUTABLE}" cc -target "${zig_arch}-macos.${CELL_MACOS_MIN_VERSION}")
set(CMAKE_CXX_COMPILER "${CELL_ZIG_EXECUTABLE}" c++ -target "${zig_arch}-macos.${CELL_MACOS_MIN_VERSION}")
set(CMAKE_AR "${CELL_ZIG_EXECUTABLE}")
# Index archives in the build rule. CMake's Darwin installer expects
# CMAKE_RANLIB to be a standalone executable and cannot pass a Zig subcommand.
set(CMAKE_RANLIB "" CACHE FILEPATH "Archives are indexed by the Zig build rules" FORCE)
set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> ar qc <TARGET> <LINK_FLAGS> <OBJECTS>")
set(CMAKE_CXX_ARCHIVE_APPEND "<CMAKE_AR> ar q <TARGET> <LINK_FLAGS> <OBJECTS>")
set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_AR> ranlib <TARGET>")
set(CMAKE_C_ARCHIVE_CREATE "${CMAKE_CXX_ARCHIVE_CREATE}")
set(CMAKE_C_ARCHIVE_APPEND "${CMAKE_CXX_ARCHIVE_APPEND}")
set(CMAKE_C_ARCHIVE_FINISH "${CMAKE_CXX_ARCHIVE_FINISH}")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CELL_ZIG_EXECUTABLE CELL_MACOS_ARCH CELL_MACOS_MIN_VERSION)

set(CMAKE_OBJCXX_COMPILER "${CMAKE_CXX_COMPILER}" CACHE STRING "Darwin Objective-C++ compiler" FORCE)
set(CMAKE_OBJCXX_COMPILER_TARGET "" CACHE STRING "Target already passed to Zig" FORCE)
set(CMAKE_OBJCXX_ARCHIVE_CREATE "${CMAKE_CXX_ARCHIVE_CREATE}")
set(CMAKE_OBJCXX_ARCHIVE_APPEND "${CMAKE_CXX_ARCHIVE_APPEND}")
set(CMAKE_OBJCXX_ARCHIVE_FINISH "${CMAKE_CXX_ARCHIVE_FINISH}")

# Optional codec assembly must use the Darwin compiler driver as well.
set(CMAKE_ASM_COMPILER "${CMAKE_C_COMPILER}" CACHE STRING "Darwin assembler driver" FORCE)
