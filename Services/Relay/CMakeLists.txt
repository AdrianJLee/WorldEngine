set(juice_dir "${WE_ROOT}/third_party/libdatachannel/deps/libjuice")

# The adapter is specific to the pinned server's I/O call sites. A dependency
# update must fail closed until those sites and the deployment test are reviewed.
file(READ "${juice_dir}/src/server.c" juice_server_source)
string(REPLACE "\r\n" "\n" juice_server_source "${juice_server_source}")
string(SHA256 juice_server_digest "${juice_server_source}")
if(NOT juice_server_digest STREQUAL "62c7ff155650c6d699d6176fe905307555c3512248cd91cbced29622642099ab")
    message(FATAL_ERROR "Unreviewed libjuice server revision. Check WorldRelay's adapter before upgrading.")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${juice_dir}/src/server.c")

add_executable(WorldRelay Main.cpp ServerAdapter.c ServerAdapter.h)
target_compile_features(WorldRelay PRIVATE cxx_std_17 c_std_11)
target_include_directories(WorldRelay PRIVATE "${juice_dir}/src" "${juice_dir}/include/juice")
target_link_libraries(WorldRelay PRIVATE LibJuice::LibJuiceStatic)
if(WIN32)
    target_compile_definitions(WorldRelay PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(WorldRelay PRIVATE ws2_32)
endif()
install(TARGETS WorldRelay RUNTIME DESTINATION bin)
install(FILES "${juice_dir}/LICENSE" DESTINATION share/WorldRelay RENAME libjuice-LICENSE)
install(FILES README.md DESTINATION share/WorldRelay)
