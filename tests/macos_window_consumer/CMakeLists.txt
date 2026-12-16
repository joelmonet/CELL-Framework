cmake_minimum_required(VERSION 3.24)
project(CellMacWindowConsumer LANGUAGES CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR "The Cell macOS window probe requires a macOS target")
endif()

find_package(Cell CONFIG REQUIRED COMPONENTS UI)
add_executable(cell_macos_window_probe MACOSX_BUNDLE main.cpp)
target_link_libraries(cell_macos_window_probe PRIVATE Cell::UI)
set_target_properties(cell_macos_window_probe PROPERTIES
    OUTPUT_NAME "Cell Window Probe" MACOSX_BUNDLE_GUI_IDENTIFIER org.cell.tests.window-probe)
