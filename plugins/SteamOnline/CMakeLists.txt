if(NOT WE_NETWORK_STEAM)
    return()
endif()

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "SteamOnline requires a Windows x64 MSVC build")
endif()

set(WE_STEAMWORKS_SDK "$ENV{WE_STEAMWORKS_SDK}" CACHE PATH
    "Authorized Steamworks SDK directory containing public/ and redistributable_bin/")
set(_steam_redist "${WE_STEAMWORKS_SDK}/redistributable_bin/win64")
foreach(_file IN ITEMS "${WE_STEAMWORKS_SDK}/public/steam/steam_api.h"
                       "${_steam_redist}/steam_api64.lib" "${_steam_redist}/steam_api64.dll")
    if(NOT WE_STEAMWORKS_SDK OR NOT EXISTS "${_file}" OR IS_DIRECTORY "${_file}")
        message(FATAL_ERROR "WE_NETWORK_STEAM requires an authorized WE_STEAMWORKS_SDK. Missing: ${_file}")
    endif()
endforeach()

if(POLICY CMP0112)
    cmake_policy(SET CMP0112 NEW)
endif()

# Match PluginManager::PluginBuildTarget and the engine's development binary roots.
add_library(WePlugin_SteamOnline SHARED src/SteamOnline.cpp)
set_target_properties(WePlugin_SteamOnline PROPERTIES
    OUTPUT_NAME SteamOnline
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/plugins")
target_compile_definitions(WePlugin_SteamOnline PRIVATE WLD_PLATFORM_WINDOWS NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(WePlugin_SteamOnline SYSTEM PRIVATE "${WE_STEAMWORKS_SDK}/public")
target_link_libraries(WePlugin_SteamOnline PRIVATE World "${_steam_redist}/steam_api64.lib" delayimp shell32)
target_link_options(WePlugin_SteamOnline PRIVATE /DELAYLOAD:steam_api64.dll /DELAY:UNLOAD)
add_custom_target(SteamOnline)
add_dependencies(SteamOnline WePlugin_SteamOnline)

# Loading the entry plugin must work on a dedicated server with no Steam client.
# Never put an SDK dependency in the directory scanned for WePluginQuery.
foreach(_host IN ITEMS Runtime Editor)
    if(TARGET ${_host})
        set(_destination "$<TARGET_FILE_DIR:${_host}>/bin/online/steam")
        add_custom_command(TARGET WePlugin_SteamOnline POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_destination}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_steam_redist}/steam_api64.dll" "${_destination}"
            VERBATIM)
    endif()
endforeach()
