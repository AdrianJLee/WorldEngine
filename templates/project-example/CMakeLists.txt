cmake_minimum_required(VERSION 3.16)

# ============================================================================
# WorldEngine Project Build Script for `Game.dll`
#
# Build Modes:
#   * Source Tree Mode (default): `add_subdirectory(<EngineRoot>)` is invoked.
#     Only builds the runtime core (WorldRuntime.dll) and project Game module.
#   * Fast Path (WE_ENGINE_BUILD_DIR pointing to an existing build directory):
#     Links against prebuilt WorldRuntime.lib and runs prebuilt schema-compiler.exe.
#
# Output location:
#   <ProjectRoot>/build/x64-<Config>/bin/<Config>/Game/<Config>/Game.dll
#
# Discovery Order:
#   1) -DWE_ROOT=<EngineRoot> or environment variable WE_ROOT
#   2) <ProjectRoot>/.we/engine-root.txt
#   3) Relative path <ProjectRoot>/../..
#   4) Existing launcher scripts (*-Edit.cmd / *-Play.cmd)
# ============================================================================

set(_we_root_file "${CMAKE_CURRENT_SOURCE_DIR}/.we/engine-root.txt")
set(_we_fact_root "")
if(EXISTS "${_we_root_file}")
    file(READ "${_we_root_file}" _we_root_text)
    string(REPLACE "\r" "" _we_root_text "${_we_root_text}")
    string(REGEX REPLACE "\n.*" "" _we_root_text "${_we_root_text}")
    string(STRIP "${_we_root_text}" _we_root_text)
    if(_we_root_text)
        file(TO_CMAKE_PATH "${_we_root_text}" _we_fact_root)
    endif()
endif()

set(WE_ROOT "" CACHE PATH "WorldEngine engine root (the checkout that owns CMakeLists.txt, Engine/ and Game/)")
if(NOT WE_ROOT AND DEFINED ENV{WE_ROOT})
    file(TO_CMAKE_PATH "$ENV{WE_ROOT}" WE_ROOT)
    message(STATUS "WorldEngine engine root (environment WE_ROOT): ${WE_ROOT}")
endif()

if(NOT WE_ROOT AND _we_fact_root)
    set(WE_ROOT "${_we_fact_root}")
    message(STATUS "WorldEngine engine root (.we/engine-root.txt): ${WE_ROOT}")
endif()

if(NOT WE_ROOT)
    get_filename_component(_we_relative_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    if(EXISTS "${_we_relative_root}/Engine/CMakeLists.txt" AND EXISTS "${_we_relative_root}/Game/CMakeLists.txt")
        set(WE_ROOT "${_we_relative_root}")
        message(STATUS "WorldEngine engine root (relative layout): ${WE_ROOT}")
    endif()
endif()

if(NOT WE_ROOT)
    file(GLOB _we_launcher_cmds "${CMAKE_CURRENT_SOURCE_DIR}/*-Edit.cmd" "${CMAKE_CURRENT_SOURCE_DIR}/*-Play.cmd")
    foreach(_we_launcher IN LISTS _we_launcher_cmds)
        if(NOT WE_ROOT)
            file(READ "${_we_launcher}" _we_launcher_text)
            string(REGEX MATCH "WE_ROOT=([^\"\r\n]+)" _we_launcher_match "${_we_launcher_text}")
            if(_we_launcher_match)
                file(TO_CMAKE_PATH "${CMAKE_MATCH_1}" WE_ROOT)
                message(STATUS "WorldEngine engine root (legacy ${_we_launcher}): ${WE_ROOT}")
            endif()
        endif()
    endforeach()
endif()

if(NOT WE_ROOT OR NOT EXISTS "${WE_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR
        "WorldEngine engine root not found. Pass -DWE_ROOT=<engine checkout>, set the WE_ROOT "
        "environment variable, or write the path into <project>/.we/engine-root.txt; it must be the "
        "directory that owns CMakeLists.txt, Engine/ and Game/.")
endif()
file(TO_CMAKE_PATH "${WE_ROOT}" WE_ROOT)

set(_we_cached_root "")
set(_we_cached_engine_build_dir "")
if(EXISTS "${CMAKE_BINARY_DIR}/CMakeCache.txt")
    file(READ "${CMAKE_BINARY_DIR}/CMakeCache.txt" _we_cache_text)
    if(_we_cache_text MATCHES "\nWE_ROOT:[A-Za-z]*=([^\r\n]*)")
        set(_we_cached_root "${CMAKE_MATCH_1}")
    endif()
    if(_we_cache_text MATCHES "\nWE_ENGINE_BUILD_DIR:[A-Za-z]*=([^\r\n]*)")
        set(_we_cached_engine_build_dir "${CMAKE_MATCH_1}")
    endif()
endif()

macro(_we_canonical_path _out _value)
    file(TO_CMAKE_PATH "${_value}" ${_out})
    string(REGEX REPLACE "/+$" "" ${_out} "${${_out}}")
    if(WIN32)
        string(TOLOWER "${${_out}}" ${_out})
    endif()
endmacro()

if(_we_fact_root AND _we_cached_root)
    _we_canonical_path(_we_cached_root_canon "${_we_cached_root}")
    _we_canonical_path(_we_root_canon "${WE_ROOT}")
    _we_canonical_path(_we_fact_root_canon "${_we_fact_root}")
    if(NOT _we_fact_root_canon STREQUAL _we_cached_root_canon)
        if(_we_root_canon STREQUAL _we_cached_root_canon)
            message(FATAL_ERROR
                "The engine root changed after this build directory was configured, so the cached root\n"
                "would win. Delete the project build directory and configure again:\n"
                "    ${CMAKE_BINARY_DIR}")
        else()
            message(STATUS "WE_ROOT=${WE_ROOT} was given explicitly and overrides "
                "${_we_root_file} (${_we_fact_root}); the cached value was ${_we_cached_root}")
        endif()
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Build type: Debug or Release (fast mode selects the engine build dir with it)" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release)
    message(STATUS "CMAKE_BUILD_TYPE was empty; defaulting to Debug")
endif()

set(WE_ENGINE_BUILD_DIR "" CACHE PATH
    "Prebuilt engine build directory to reuse (e.g. <engine>/build/x64-Debug); empty = probe <engine>/build/x64-<config>, then source mode")
if(NOT WE_ENGINE_BUILD_DIR AND DEFINED ENV{WE_ENGINE_BUILD_DIR})
    file(TO_CMAKE_PATH "$ENV{WE_ENGINE_BUILD_DIR}" WE_ENGINE_BUILD_DIR)
endif()
set(_we_build_dir_raw "${WE_ENGINE_BUILD_DIR}")
if(WE_ENGINE_BUILD_DIR)
    get_filename_component(WE_ENGINE_BUILD_DIR "${WE_ENGINE_BUILD_DIR}" ABSOLUTE)
    file(TO_CMAKE_PATH "${WE_ENGINE_BUILD_DIR}" WE_ENGINE_BUILD_DIR)
    set(_we_fast_path_explicit TRUE)
else()
    set(_we_fast_path_explicit FALSE)
endif()

set(WE_FORCE_SOURCE_MODE OFF CACHE BOOL "Ignore prebuilt engine build dirs and build the engine from source")
if(DEFINED ENV{WE_FORCE_SOURCE_MODE} AND NOT "$ENV{WE_FORCE_SOURCE_MODE}" STREQUAL ""
        AND NOT "$ENV{WE_FORCE_SOURCE_MODE}" STREQUAL "0")
    set(WE_FORCE_SOURCE_MODE ON)
endif()

if(WE_FORCE_SOURCE_MODE)
    if(WE_ENGINE_BUILD_DIR)
        message(STATUS "WE_FORCE_SOURCE_MODE is on; ignoring WE_ENGINE_BUILD_DIR=${WE_ENGINE_BUILD_DIR}")
    endif()
    set(WE_ENGINE_BUILD_DIR "")
    set(_we_fast_path_explicit FALSE)
elseif(NOT WE_ENGINE_BUILD_DIR)
    set(_we_probe_build_dir "${WE_ROOT}/build/x64-${CMAKE_BUILD_TYPE}")
    if(EXISTS "${_we_probe_build_dir}/Engine/${CMAKE_BUILD_TYPE}/WorldRuntime.lib"
            AND EXISTS "${_we_probe_build_dir}/Engine/generators/schema-compiler/${CMAKE_BUILD_TYPE}/schema-compiler.exe")
        set(WE_ENGINE_BUILD_DIR "${_we_probe_build_dir}")
        message(STATUS "Prebuilt engine found, using the fast path: ${WE_ENGINE_BUILD_DIR}")
    elseif(EXISTS "${_we_probe_build_dir}")
        message(STATUS "Engine build dir ${_we_probe_build_dir} is missing the ${CMAKE_BUILD_TYPE} "
            "WorldRuntime.lib or schema-compiler.exe; building the engine from source instead "
            "(build the engine there for the fast path).")
    endif()
endif()

if(_we_cached_engine_build_dir AND WE_ENGINE_BUILD_DIR)
    _we_canonical_path(_we_cached_build_dir_canon "${_we_cached_engine_build_dir}")
    _we_canonical_path(_we_build_dir_canon "${_we_build_dir_raw}")
    set(_we_env_build_dir "")
    if(DEFINED ENV{WE_ENGINE_BUILD_DIR} AND NOT "$ENV{WE_ENGINE_BUILD_DIR}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{WE_ENGINE_BUILD_DIR}" _we_env_build_dir)
    endif()
    if(_we_build_dir_canon STREQUAL _we_cached_build_dir_canon AND _we_env_build_dir)
        _we_canonical_path(_we_env_build_dir_canon "${_we_env_build_dir}")
        if(NOT _we_env_build_dir_canon STREQUAL _we_build_dir_canon)
            message(FATAL_ERROR
                "The prebuilt engine build directory passed in this run was dropped because the cached\n"
                "value wins; delete the project build directory and configure again, or pass\n"
                "-DWE_ENGINE_BUILD_DIR=<new engine build dir> to override:\n"
                "    ${CMAKE_BINARY_DIR}")
        endif()
    endif()
endif()

if(WE_ENGINE_BUILD_DIR)
    set(WE_FAST_WORLD_LIB "${WE_ENGINE_BUILD_DIR}/Engine/${CMAKE_BUILD_TYPE}/WorldRuntime.lib")
    set(WE_FAST_WORLD_DLL "${WE_ENGINE_BUILD_DIR}/Engine/${CMAKE_BUILD_TYPE}/WorldRuntime.dll")
    set(WE_FAST_WORLD_PDB "${WE_ENGINE_BUILD_DIR}/Engine/${CMAKE_BUILD_TYPE}/WorldRuntime.pdb")
    set(WE_FAST_SCHEMA_COMPILER "${WE_ENGINE_BUILD_DIR}/Engine/generators/schema-compiler/${CMAKE_BUILD_TYPE}/schema-compiler.exe")
    set(_we_missing_artifacts "")
    foreach(_we_artifact "${WE_FAST_WORLD_LIB}" "${WE_FAST_WORLD_DLL}" "${WE_FAST_SCHEMA_COMPILER}")
        if(NOT EXISTS "${_we_artifact}")
            list(APPEND _we_missing_artifacts "${_we_artifact}")
        endif()
    endforeach()
    if(_we_missing_artifacts)
        if(_we_fast_path_explicit)
            string(REPLACE ";" "\n  " _we_missing_text "${_we_missing_artifacts}")
            message(FATAL_ERROR
                "WE_ENGINE_BUILD_DIR=${WE_ENGINE_BUILD_DIR} is not a usable prebuilt engine build for "
                "configuration '${CMAKE_BUILD_TYPE}'.\nMissing:\n  ${_we_missing_text}\n"
                "Either the engine was not built for '${CMAKE_BUILD_TYPE}' (configuration mismatch) or "
                "the path is wrong. Build the engine there (configure with "
                "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}, build with --config ${CMAKE_BUILD_TYPE}), or "
                "unset WE_ENGINE_BUILD_DIR to build the engine from source.")
        else()
            message(STATUS "Auto-detected engine build directory is incomplete; falling back to source mode.")
            set(WE_ENGINE_BUILD_DIR "")
        endif()
    endif()
endif()

get_filename_component(_we_project_name "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
project("${_we_project_name}" LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(WLD_GAME_PROJECT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# src/Tools/ contains project tools, excluded from Game.dll
# src/Tools/ contains project tools, excluded from Game.dll
# src/Tools/ contains project tools, excluded from Game.dll
set(WE_PROJECT_RUNNER_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/Tools/ProjectRun.cpp")

function(_we_add_project_runner _we_target)
    add_executable(${_we_target} WIN32 "${WE_PROJECT_RUNNER_SOURCE}")
    target_compile_definitions(${_we_target} PRIVATE
        WLD_BUILD_TYPE="${CMAKE_BUILD_TYPE}/"
        WLD_OUTPUT_DIR="build/x64-${CMAKE_BUILD_TYPE}/"
    )
    if(MSVC)
        target_compile_options(${_we_target} PRIVATE "/utf-8")
        set_property(TARGET ${_we_target} PROPERTY MSVC_RUNTIME_LIBRARY
            "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_dependencies(${_we_target} Game)
    target_link_libraries(${_we_target} PRIVATE user32 shell32)
    set_target_properties(${_we_target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endfunction()

function(_we_add_project_plugins)
    if(NOT WLD_ENGINE_ROOT)
        set(WLD_ENGINE_ROOT "${WE_ROOT}")   # Engine root for source-tree mode
    endif()
    file(GLOB _we_project_plugin_cmakelists
        "${CMAKE_CURRENT_SOURCE_DIR}/plugins/*/CMakeLists.txt")
    foreach(_we_project_plugin_cmakelists_item IN LISTS _we_project_plugin_cmakelists)
        get_filename_component(_we_project_plugin_dir "${_we_project_plugin_cmakelists_item}" DIRECTORY)
        get_filename_component(_we_project_plugin_name "${_we_project_plugin_dir}" NAME)
        message(STATUS "WorldEngine project plugin: ${_we_project_plugin_dir}")
        add_subdirectory("${_we_project_plugin_dir}" "plugins/${_we_project_plugin_name}")
    endforeach()
endfunction()

if(NOT WE_ENGINE_BUILD_DIR)
    message(STATUS "WorldEngine build mode: source (add_subdirectory ${WE_ROOT})")
    add_subdirectory("${WE_ROOT}" "${CMAKE_BINARY_DIR}/engine")
    _we_add_project_plugins()
# src/Tools/ contains project tools, excluded from Game.dll
# src/Tools/ contains project tools, excluded from Game.dll
    _we_add_project_runner(ProjectRun)
    return()
endif()

message(STATUS "WorldEngine build mode: fast path (prebuilt engine: ${WE_ENGINE_BUILD_DIR})")

set(WLD_ENGINE_ROOT "${WE_ROOT}")

add_library(World SHARED IMPORTED GLOBAL)
set(_we_world_include_dirs
    "${WLD_ENGINE_ROOT}/Engine/src"
    "${WLD_ENGINE_ROOT}/third_party/glm"
    "${WLD_ENGINE_ROOT}/third_party/entt/include"
    "${WLD_ENGINE_ROOT}/third_party/yaml/include"
    "${WLD_ENGINE_ROOT}/third_party/spdlog/include"
    "${WLD_ENGINE_ROOT}/third_party/box2d/src"
    "${WLD_ENGINE_ROOT}/third_party/box2d/include"
)
set_target_properties(World PROPERTIES
    IMPORTED_IMPLIB "${WE_FAST_WORLD_LIB}"
    IMPORTED_LOCATION "${WE_FAST_WORLD_DLL}"
    INTERFACE_INCLUDE_DIRECTORIES "${_we_world_include_dirs}"
)

if(DEFINED ENV{WLD_SLANG_DIR} AND NOT "$ENV{WLD_SLANG_DIR}" STREQUAL "")
    set(_we_slang_dir "$ENV{WLD_SLANG_DIR}")
else()
    set(_we_slang_dir "${WLD_ENGINE_ROOT}/vendor/tools/slang/bin")
endif()
file(TO_CMAKE_PATH "${_we_slang_dir}" _we_slang_dir)

set(_we_world_public_defines
    "WLD_BUILD_TYPE=\"${CMAKE_BUILD_TYPE}/\""
    "WLD_REPO_ROOT=\"${WLD_ENGINE_ROOT}\""
    "WLD_EDITOR_DIR=\"${WLD_ENGINE_ROOT}/Editor/\""
    "WLD_LOCAL_DIR=\"${WLD_ENGINE_ROOT}/local/\""
    "WLD_GAME_DIR=\"${WLD_ENGINE_ROOT}/Game/\""
    "WLD_PROJECT_DIR=\"${WLD_ENGINE_ROOT}/projects/\""
    "WLD_ASSETPATH=\"${WLD_ENGINE_ROOT}/projects/assets\""
    "WLD_TEST_ASSETPATH=\"${WLD_ENGINE_ROOT}/tests/fixtures/content\""
    "WLD_OUTPUT_DIR=\"build/x64-${CMAKE_BUILD_TYPE}/\""
    "WLD_WORLD_DIR=\"${WLD_ENGINE_ROOT}/Engine/\""
    "WLD_SLANG_DIR=\"${_we_slang_dir}\""
    "WLD_CORE_DIR=\"${WLD_ENGINE_ROOT}/Engine/\""
    "WLD_ROOT_DIR=\"${WLD_ENGINE_ROOT}/\""
    "WLD_INTERMEDIATE_DIR=\"${CMAKE_BINARY_DIR}/intermediate/\""
)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND _we_world_public_defines "WLD_DEBUG")
endif()
target_compile_definitions(World INTERFACE ${_we_world_public_defines})

set(WLD_GAME_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(NOT IS_DIRECTORY "${WLD_GAME_SRC_DIR}")
    message(FATAL_ERROR "game project has no src/ directory: ${WLD_GAME_SRC_DIR} "
    "(Project C++ sources follow docs/dev/project-standard.md under <ProjectRoot>/src/**)")
endif()

set(WLD_GAME_HOOK_DEFINE "WLD_GAME_NO_PROJECT_HOOK=1")
if(EXISTS "${WLD_GAME_SRC_DIR}/GameProject.cpp")
    set(WLD_GAME_HOOK_DEFINE "")
    message(STATUS "WorldEngine Game module: project systems hook = ${WLD_GAME_SRC_DIR}/GameProject.cpp")
else()
    message(STATUS "WorldEngine Game module: no src/GameProject.cpp; compiling the empty systems hook")
endif()

file(GLOB GAME_SCHEMA_DISCOVERY CONFIGURE_DEPENDS
    "${WLD_GAME_SRC_DIR}/Components/*.h"
)
set(GAME_SCHEMA_ENGINE_SKELETON FALSE)
if(NOT GAME_SCHEMA_DISCOVERY)
    set(GAME_SCHEMA_ENGINE_SKELETON TRUE)
    message(STATUS "WorldEngine Game module: project declares no schema types; "
        "compiling the engine's empty-module registration")
endif()

set(GAME_SCHEMA_SRC_DIR "${WLD_GAME_SRC_DIR}/Generated")
set(GAME_SCHEMA_MANIFEST "${GAME_SCHEMA_SRC_DIR}/Game.manifest")
set(GAME_SCHEMA_GEN_DIR "${CMAKE_BINARY_DIR}/game-schema")
set(GAME_SCHEMA_STAMP "${GAME_SCHEMA_GEN_DIR}/game-schema.stamp")
set(GAME_SCHEMA_GENERATED_HEADER "${GAME_SCHEMA_SRC_DIR}/Game/GameSchemaRegistration.h")
set(GAME_SCHEMA_GENERATED_SOURCE "${GAME_SCHEMA_SRC_DIR}/Game/GameSchemaRegistration.cpp")
set(GAME_SCHEMA_ENGINE_SKELETON_SOURCE "${WLD_ENGINE_ROOT}/Game/src/Generated/Game/GameSchemaRegistration.cpp")

if(GAME_SCHEMA_ENGINE_SKELETON)
    add_custom_target(GameSchema)
else()
    add_custom_target(GameSchema
        COMMAND ${CMAKE_COMMAND}
            "-DWLD_GAME_SRC_DIR=${WLD_GAME_SRC_DIR}"
            "-DWLD_GAME_PROJECT_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWLD_GAME_SCHEMA_COMPILER=${WE_FAST_SCHEMA_COMPILER}"
            "-DWLD_GAME_SCHEMA_GEN_DIR=${GAME_SCHEMA_GEN_DIR}"
            "-DWLD_GAME_SCHEMA_STAMP=${GAME_SCHEMA_STAMP}"
            "-DWLD_GAME_SCHEMA_MANIFEST=${GAME_SCHEMA_MANIFEST}"
            "-DWLD_GAME_SCHEMA_HEADER=${GAME_SCHEMA_GENERATED_HEADER}"
            "-DWLD_GAME_SCHEMA_SOURCE=${GAME_SCHEMA_GENERATED_SOURCE}"
            "-DWLD_GAME_SCHEMA_ENGINE_API=${WLD_ENGINE_ROOT}/Game/src/GameAPI.h"
            "-DWLD_ENGINE_ROOT=${WLD_ENGINE_ROOT}"
            -P "${WLD_ENGINE_ROOT}/Game/cmake/game-schema-build.cmake"
        WORKING_DIRECTORY "${WLD_ENGINE_ROOT}"
        COMMENT "Game schema: build-time input discovery + manifest sync (prebuilt schema-compiler, ${WLD_GAME_SRC_DIR})"
        VERBATIM
    )
endif()

add_library(Game SHARED)
set_target_properties(Game PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/Game"
)

if(WIN32)
    target_compile_definitions(Game PRIVATE WLD_PLATFORM_WINDOWS)
    if(MSVC)
# /bigobj: GameSchemaRegistration.cpp exceeds MSVC section limit (C1128); keep consistent with World target.
        target_compile_options(Game PRIVATE "/utf-8" "/bigobj")
    endif()
endif()

target_compile_definitions(Game PRIVATE
    _CRT_SECURE_NO_WARNINGS
    YAML_CPP_STATIC_DEFINE
    WLD_CURRENT_DIR="${WLD_ENGINE_ROOT}/Game/"
    GAME_BUILD_DLL
    ${WLD_GAME_HOOK_DEFINE}
)

# Module skeleton (WeGameModuleQuery / GameLayer); other sources live in <ProjectRoot>/src
set(GAME_SKELETON_SOURCES
    "${WLD_ENGINE_ROOT}/Game/src/GameAPI.cpp"
    "${WLD_ENGINE_ROOT}/Game/src/GameLayer.cpp"
)
file(GLOB_RECURSE GAME_MODULE_SOURCES CONFIGURE_DEPENDS
    "${WLD_GAME_SRC_DIR}/*.h"
    "${WLD_GAME_SRC_DIR}/*.cpp"
)
foreach(_skeleton IN LISTS GAME_SKELETON_SOURCES)
    list(REMOVE_ITEM GAME_MODULE_SOURCES "${_skeleton}")
endforeach()
# src/Tools/ contains project tools, excluded from Game.dll
list(REMOVE_ITEM GAME_MODULE_SOURCES "${WE_PROJECT_RUNNER_SOURCE}")
list(REMOVE_ITEM GAME_MODULE_SOURCES "${GAME_SCHEMA_GENERATED_SOURCE}")
list(REMOVE_ITEM GAME_MODULE_SOURCES "${GAME_SCHEMA_ENGINE_SKELETON_SOURCE}")

if(GAME_SCHEMA_ENGINE_SKELETON)
    set(GAME_SCHEMA_ACTIVE_SOURCE "${GAME_SCHEMA_ENGINE_SKELETON_SOURCE}")
else()
    set_source_files_properties("${GAME_SCHEMA_GENERATED_SOURCE}" PROPERTIES GENERATED TRUE)
    set(GAME_SCHEMA_ACTIVE_SOURCE "${GAME_SCHEMA_GENERATED_SOURCE}")
endif()

target_sources(Game PRIVATE
    ${GAME_SKELETON_SOURCES}
    ${GAME_MODULE_SOURCES}
    "${GAME_SCHEMA_ACTIVE_SOURCE}"
)
target_include_directories(Game PRIVATE
    "${WLD_ENGINE_ROOT}/Game/src"
    "${WLD_GAME_SRC_DIR}"
)
add_dependencies(Game GameSchema)

# Fast path: World is an imported target providing include and lib directories
target_link_libraries(Game PRIVATE World)

add_custom_command(TARGET Game POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${WE_FAST_WORLD_DLL}"
        "$<TARGET_FILE_DIR:Game>"
    COMMENT "Copying WorldRuntime.dll next to Game.dll (from ${WE_FAST_WORLD_DLL})"
    VERBATIM
)

# Copy PDB for debugging when available
# Copy PDB for debugging when available
if(EXISTS "${WE_FAST_WORLD_PDB}")
    add_custom_command(TARGET Game POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WE_FAST_WORLD_PDB}"
            "$<TARGET_FILE_DIR:Game>"
        COMMENT "Copying WorldRuntime.pdb next to Game.dll (engine debug symbols, from ${WE_FAST_WORLD_PDB})"
        VERBATIM
    )
else()
    message(WARNING
        "WorldEngine engine PDB is missing: ${WE_FAST_WORLD_PDB}\n"
        "Engine PDB missing; runtime debugging will proceed without engine symbols.")
endif()

# src/Tools/ contains project tools, excluded from Game.dll
_we_add_project_runner(ProjectRun)

# ---- Project Tests ----
_we_add_project_plugins()
