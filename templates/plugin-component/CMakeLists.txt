#
add_library(WePlugin_{{PluginDir}} SHARED src/plugin.cpp)

set_target_properties(WePlugin_{{PluginDir}} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "{{PluginDir}}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/plugins"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/plugins"
)

target_compile_features(WePlugin_{{PluginDir}} PRIVATE cxx_std_17)
target_include_directories(WePlugin_{{PluginDir}} PRIVATE "${WLD_ENGINE_ROOT}/Engine/src")
target_compile_definitions(WePlugin_{{PluginDir}} PRIVATE
    _CRT_SECURE_NO_WARNINGS
    NOMINMAX
)
if(WIN32)
    target_compile_definitions(WePlugin_{{PluginDir}} PRIVATE WLD_PLATFORM_WINDOWS)
endif()
if(MSVC)
    target_compile_options(WePlugin_{{PluginDir}} PRIVATE /utf-8)
endif()
