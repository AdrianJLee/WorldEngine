project(Editor)

add_executable(Editor)

if(WIN32)
    # Publishing is optional. Never resolve Python through a game's working directory.
    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        file(TO_CMAKE_PATH "${Python3_EXECUTABLE}" _world_publish_python)
        set_property(SOURCE src/WUI/Panels/NetworkPublish.cpp src/Project/ProjectScaffolder.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS "WLD_PUBLISH_PYTHON=\"${_world_publish_python}\"")
    endif()
    target_compile_definitions(Editor PRIVATE
        WLD_PLATFORM_WINDOWS
    )

    if(MSVC)
        target_compile_options(Editor PRIVATE "/utf-8")
    endif()

endif()


target_compile_definitions(Editor PRIVATE 
    _CRT_SECURE_NO_WARNINGS
    YAML_CPP_STATIC_DEFINE
    WLD_CURRENT_DIR="${CMAKE_SOURCE_DIR}/Editor/"
)



file(GLOB_RECURSE EDITOR_SOURCES CONFIGURE_DEPENDS
    "src/*.h"
    "src/*.cpp"
)
target_sources(Editor PRIVATE 
    ${EDITOR_SOURCES}
    "${CMAKE_SOURCE_DIR}/Engine/src/World/Profiling/GlobalAllocHooks.cpp"
)

# The editor builds these visible rows and docking commands on every frame.
# Use the engine's opt-out for source-level debugging of the same hot path.
if(WORLD_OPTIMIZE_DEBUG_HOT_PATHS AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
   AND CMAKE_GENERATOR MATCHES "Visual Studio" AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
    set(_editor_debug_kernels
        src/WUI/Shell/EditorShell_DockingLayout.cpp
        src/WUI/Panels/ContentBrowserPanel.cpp
        src/WUI/Panels/ContentBrowserPanel_TextureOps.cpp
        src/WUI/Panels/LevelPanel.cpp
        src/WUI/Panels/HierarchyPanel.cpp
        src/WUI/Panels/ViewportPanel.cpp)
    set_property(SOURCE ${_editor_debug_kernels} APPEND PROPERTY
        VS_SETTINGS "$<$<CONFIG:Debug>:BasicRuntimeChecks=Default>")
    set_property(SOURCE ${_editor_debug_kernels} APPEND PROPERTY
        COMPILE_OPTIONS "$<$<CONFIG:Debug>:/O2;/Ob2;/Zo>")
endif()

# 与 Engine 的"一个 target 一个 include 根"同口径:Editor 内部头文件按
# Editor/src 下的规范路径引用(如 "WUI/Panels/X.h"、"App/EditorLayer.h"),
# 不再依赖 include 时相对当前文件的 ../ 形式(2026-10-03 源码分类整理)。
target_include_directories(Editor PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(Editor PRIVATE
    yaml-cpp
    World
    # AI 控制通道(TCP 回环,JSON 行协议):winsock2。
    ws2_32
    # 2026-09-30:复用已打开的 VS 实例(Running Object Table + DTE 晚期绑定)。
    ole32
)

add_custom_command(TARGET Editor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:World>"
        "$<TARGET_FILE_DIR:Editor>"
    COMMENT "Copying WorldRuntime.dll next to Editor.exe"
    VERBATIM
)

# Publish the binaries for this build tree and configuration, even for an isolated verification build.
set_property(SOURCE src/Core/EditorCooker.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    WLD_COOK_RUNTIME_DIR="$<TARGET_FILE_DIR:Runtime>"
    WLD_COOK_GAME_DLL="$<TARGET_FILE:Game>"
    WLD_COOK_CONFIG="$<CONFIG>")
