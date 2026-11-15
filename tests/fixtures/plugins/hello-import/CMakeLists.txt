#
add_library(WePlugin_hello-import SHARED src/HelloImport.cpp)

set_target_properties(WePlugin_hello-import PROPERTIES
    PREFIX ""
    OUTPUT_NAME "hello-import"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/plugins"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/plugins"
)

target_compile_features(WePlugin_hello-import PRIVATE cxx_std_17)
target_include_directories(WePlugin_hello-import PRIVATE "${WLD_ENGINE_ROOT}/Engine/src")
target_compile_definitions(WePlugin_hello-import PRIVATE
    _CRT_SECURE_NO_WARNINGS
    NOMINMAX
)
if(WIN32)
    target_compile_definitions(WePlugin_hello-import PRIVATE WLD_PLATFORM_WINDOWS)
endif()
if(MSVC)
    target_compile_options(WePlugin_hello-import PRIVATE /utf-8)
endif()
