if(NOT WE_NETWORK_EOS)
    return()
endif()

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "EOSOnline requires a Windows x64 MSVC build")
endif()

set(WE_EOS_SDK "$ENV{WE_EOS_SDK}" CACHE PATH
    "Authorized Epic Online Services PC SDK root containing Include/, Lib/ and Bin/")
set(_eos_name EOSSDK-Win64-Shipping)
foreach(_file IN ITEMS Include/eos_sdk.h Include/eos_init.h Include/eos_auth.h Include/eos_connect.h
                       Include/eos_friends.h Include/eos_lobby.h
                       Lib/${_eos_name}.lib Bin/${_eos_name}.dll)
    if(NOT WE_EOS_SDK OR NOT EXISTS "${WE_EOS_SDK}/${_file}" OR IS_DIRECTORY "${WE_EOS_SDK}/${_file}")
        message(FATAL_ERROR "WE_NETWORK_EOS requires an authorized WE_EOS_SDK. Missing: ${WE_EOS_SDK}/${_file}")
    endif()
endforeach()

add_library(WePlugin_EOSOnline SHARED src/EOSOnline.cpp)
set_target_properties(WePlugin_EOSOnline PROPERTIES
    OUTPUT_NAME EOSOnline
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}/plugins")
target_compile_definitions(WePlugin_EOSOnline PRIVATE WLD_PLATFORM_WINDOWS NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(WePlugin_EOSOnline SYSTEM PRIVATE "${WE_EOS_SDK}/Include")
target_link_libraries(WePlugin_EOSOnline PRIVATE World "${WE_EOS_SDK}/Lib/${_eos_name}.lib" delayimp)
target_link_options(WePlugin_EOSOnline PRIVATE /DELAYLOAD:${_eos_name}.dll /DELAY:UNLOAD)
add_custom_target(EOSOnline DEPENDS WePlugin_EOSOnline)

# Only client hosts receive the redistributable. The plugin can register on a
# server with no SDK installed and its dependencies are never plugin entries.
if(POLICY CMP0112)
    cmake_policy(SET CMP0112 NEW)
endif()
foreach(_host IN ITEMS Runtime Editor)
    if(TARGET ${_host})
        set(_dest "$<TARGET_FILE_DIR:${_host}>/bin/online/eos")
        add_custom_command(TARGET WePlugin_EOSOnline POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_dest}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WE_EOS_SDK}/Bin/${_eos_name}.dll" "${_dest}"
            VERBATIM)
    endif()
endforeach()
