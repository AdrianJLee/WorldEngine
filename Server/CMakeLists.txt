if(NOT WIN32)
    return()
endif()

add_executable(WorldServer src/ServerMain.cpp
    "${WLD_ENGINE_ROOT}/Engine/src/World/Profiling/GlobalAllocHooks.cpp")
set(server_dir "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
set_target_properties(WorldServer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${server_dir}")
target_link_libraries(WorldServer PRIVATE World)
target_compile_definitions(WorldServer PRIVATE
    WLD_PLATFORM_WINDOWS _CRT_SECURE_NO_WARNINGS YAML_CPP_STATIC_DEFINE)
if(MSVC)
    target_compile_options(WorldServer PRIVATE /utf-8)
endif()

# Re-stage on every build of the host, even when only the project DLL changed.
# Game is queried at run time. Linking it here would defeat fail-closed loading.
add_custom_target(WorldServerModules
    COMMAND ${CMAKE_COMMAND} -E make_directory "${server_dir}/bin"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:World>" "${server_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:Game>" "${server_dir}/bin/Game.dll"
    COMMAND ${CMAKE_COMMAND} "-DOUTPUT_DIR=${server_dir}" "-DGAME_FILE=$<TARGET_FILE:Game>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/StageModule.cmake"
    DEPENDS Game World
    VERBATIM)
add_dependencies(WorldServer WorldServerModules)

# A configure-only change must never relabel a previously built Game.dll.
file(GENERATE OUTPUT "${server_dir}/Game.requested"
    CONTENT "$<IF:$<BOOL:${WLD_GAME_PROJECT_DIR}>,${WLD_GAME_PROJECT_DIR},skeleton>\n")
