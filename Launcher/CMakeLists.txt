# PROJ-3/T2: small project-side launchers (WeEdit.exe / WePlay.exe).
#
# Purpose: copy these executables into any project directory and double-click to open it with the local engine.
#   WeEdit.exe => <engine root>/<WLD_OUTPUT_DIR>Editor/<WLD_BUILD_TYPE>/Editor.exe --project <exe directory>
#   WePlay.exe => <engine root>/<WLD_OUTPUT_DIR>Runtime/<WLD_BUILD_TYPE>/Runtime.exe --project <exe directory>
#
# Hard constraints:
#  * Zero engine dependencies: does not link World/Game and does not load WorldRuntime.dll => can be copied anywhere.
#  * The same source (src/LauncherMain.cpp) is compiled twice; WLD_LAUNCH_MODE_EDIT / _PLAY selects the mode.
#  * GUI subsystem (WIN32) => double-click does not open a console window.
#  * Engine root/build layout comes from compile-time macros: Launcher does not link World, so it cannot inherit its PUBLIC definitions;
#    inject the same three macros here using the root CMakeLists conventions (see below).
#
# In-tree integration: root CMakeLists.txt calls add_subdirectory(Launcher) (maintained by the main agent).
# Standalone configuration (does not depend on the root CMake, useful for isolated builds):
#   cmake -S Launcher -B <dir> -DCMAKE_BUILD_TYPE=Debug -G "Visual Studio 18 2026" -A x64

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(Launcher LANGUAGES CXX)
    # The in-tree build sets C++17 globally; add it here for standalone builds (the source uses C++17
    # std::wstring::data() non-const overload).
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

# Engine root (compile-time constant written to WLD_REPO_ROOT): in-tree = top-level source directory; standalone = parent directory.
# -DWLD_LAUNCHER_REPO_ROOT=<dir> overrides it, used to verify missing engine root/target exe in a temporary layout
# branch (without touching real artifacts in the shared build directory).
if(NOT DEFINED WLD_LAUNCHER_REPO_ROOT)
    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        get_filename_component(WLD_LAUNCHER_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    else()
        set(WLD_LAUNCHER_REPO_ROOT "${CMAKE_SOURCE_DIR}")
    endif()
endif()

set(WLD_LAUNCHER_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/LauncherMain.cpp")

add_executable(WeEdit WIN32 "${WLD_LAUNCHER_SOURCE}")
add_executable(WePlay WIN32 "${WLD_LAUNCHER_SOURCE}")

foreach(wld_launcher_target IN ITEMS WeEdit WePlay)
    if(wld_launcher_target STREQUAL "WeEdit")
        set(wld_launcher_mode WLD_LAUNCH_MODE_EDIT)
    else()
        set(wld_launcher_mode WLD_LAUNCH_MODE_PLAY)
    endif()

    target_compile_definitions(${wld_launcher_target} PRIVATE
        ${wld_launcher_mode}
        # Must match the World PUBLIC definitions in the root CMakeLists exactly (Launcher does not link World):
        WLD_REPO_ROOT="${WLD_LAUNCHER_REPO_ROOT}"
        WLD_OUTPUT_DIR="build/x64-${CMAKE_BUILD_TYPE}/"
        WLD_BUILD_TYPE="${CMAKE_BUILD_TYPE}/"
    )

    if(MSVC)
        target_compile_options(${wld_launcher_target} PRIVATE "/utf-8")
        # The executable must be copyable to machines without the VC runtime => use the static CRT for launcher targets.
        # It links no engine libraries, so there is no cross-CRT boundary; CMP0091 is enabled by cmake_minimum_required(3.16).
        set_property(TARGET ${wld_launcher_target} PROPERTY MSVC_RUNTIME_LIBRARY
            "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()

    # System libraries only (zero third-party dependencies); output layout matches Editor/Runtime: <build>/Launcher/<config>/.
    target_link_libraries(${wld_launcher_target} PRIVATE user32 shell32)
    set_target_properties(${wld_launcher_target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Launcher")
endforeach()

# AI-native external MCP standalone launcher (WeMcp.exe / we-mcp.exe)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/WeMcp/CMakeLists.txt")
    add_subdirectory(WeMcp)
endif()
