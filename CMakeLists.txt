# Builds the Rivals 2 TAS tool with Visual Studio's C++ tools (MSVC):
#   Rivals2TAS.exe + Rivals2TAS.dll   loads the tool into the running game
#   Rivals2Offline.exe                only blocks online play
#
# From a Developer PowerShell for Visual Studio, in this folder:
#   cmake -B build
#   cmake --build build --config Release
# The programs land in build\bin\. (Or open this folder in Visual Studio.)

cmake_minimum_required(VERSION 3.21)
project(Rivals2TAS LANGUAGES CXX)

if(NOT MSVC)
    message(FATAL_ERROR "Build with Visual Studio's C++ tools (MSVC): the tool is Windows-only.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build 64-bit: the game is 64-bit.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static C runtime: the programs don't need the Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/W4)

# Every program in build\bin\ (the loader looks for the DLL next to itself).
# The generator expression stops Visual Studio adding a Release\ folder.
set(TAS_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
function(tas_program target output_name)
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${output_name}"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${TAS_OUTPUT_DIR}>"
        PDB_NAME "${target}")  # the DLL and the loader share a name
endfunction()

# The tool: hooks, overlay, save states, projects, playback, branches view.
add_library(tas_dll SHARED
    proxy/proxy.cpp
    proxy/inject_main.cpp
    proxy/display.h
    proxy/hotkeys.cpp
    proxy/hotkeys.h
    proxy/inputs.h
    proxy/overlay.cpp
    proxy/pianoroll.cpp
    proxy/pianoroll.h
    proxy/states.cpp
    proxy/project.cpp
    proxy/playback.cpp
    proxy/timeline.cpp)
target_link_libraries(tas_dll PRIVATE shell32 ole32 user32 gdi32 comdlg32 gdiplus)
tas_program(tas_dll Rivals2TAS)

# Loads the tool into the running game.
add_executable(tas_loader loader/tas.cpp)
target_compile_definitions(tas_loader PRIVATE UNICODE _UNICODE)
add_dependencies(tas_loader tas_dll)
tas_program(tas_loader Rivals2TAS)

# Blocks online play without the tool.
add_executable(tas_offline loader/offline.cpp)
target_compile_definitions(tas_offline PRIVATE UNICODE _UNICODE)
tas_program(tas_offline Rivals2Offline)

# Renders the README's screenshots with the overlay's own drawing code.
# Not built by default: cmake --build build --config Release --target tas_screenshots
add_executable(tas_screenshots EXCLUDE_FROM_ALL tools/screenshots.cpp proxy/timeline.cpp proxy/hotkeys.cpp
    proxy/pianoroll.cpp)
target_include_directories(tas_screenshots PRIVATE proxy)
target_link_libraries(tas_screenshots PRIVATE user32 gdi32 gdiplus ole32 comdlg32 shell32)
tas_program(tas_screenshots Rivals2Screenshots)
