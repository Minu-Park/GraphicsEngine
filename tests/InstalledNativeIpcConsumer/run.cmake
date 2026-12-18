cmake_minimum_required(VERSION 3.21)
if(NOT EXISTS "${producer}/cmake_install.cmake" OR NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}")
    message(FATAL_ERROR "Pass a built native HEADLESS producer and a fresh work directory.")
endif()
if(NOT DEFINED config)
    set(config Release)
endif()
# Keep the consumer exact-version check tied to the built SDK, not a fixed
# version literal that would make the probe fail after a regular version bump.
file(STRINGS "${producer}/CMakeCache.txt" producer_version
    REGEX "^CMAKE_PROJECT_VERSION:STATIC=" LIMIT_COUNT 1)
if(NOT producer_version MATCHES "^CMAKE_PROJECT_VERSION:STATIC=([0-9]+[.][0-9]+[.][0-9]+)$")
    message(FATAL_ERROR "Could not read the GraphicsEngine version from the producer.")
endif()
set(sdk_version "${CMAKE_MATCH_1}")
if(NOT generator)
    set(generator Ninja)
endif()
function(run_checked)
    execute_process(COMMAND ${ARGV} COMMAND_ERROR_IS_FATAL ANY)
endfunction()

file(MAKE_DIRECTORY "${work}")
run_checked("${CMAKE_COMMAND}" --install "${producer}" --config "${config}" --prefix "${work}/initial")
file(RENAME "${work}/initial" "${work}/relocated")
foreach(private_header IN ITEMS backend/GraphicsSharedBroker.h frameplane/GraphicsFramePlaneHost.h)
    if(EXISTS "${work}/relocated/include/GraphicsEngine/${private_header}")
        message(FATAL_ERROR "Installed an out-of-scope native FramePlane header: ${private_header}")
    endif()
endforeach()
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
    DESTINATION "${work}/external")
run_checked("${CMAKE_COMMAND}" -S "${work}/external" -B "${work}/build" -G "${generator}"
    "-DCMAKE_BUILD_TYPE=${config}" "-Dsdk_version=${sdk_version}"
    "-DCMAKE_PREFIX_PATH=${work}/relocated"
    -DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON -DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON
    -DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF)
run_checked("${CMAKE_COMMAND}" --build "${work}/build" --config "${config}")
if(WIN32)
    # Scope DLL lookup to this test process, not the machine or developer shell.
    set(ENV{PATH} "${work}/relocated/bin;$ENV{PATH}")
endif()
run_checked("${CMAKE_CTEST_COMMAND}" --test-dir "${work}/build" -C "${config}"
    --no-tests=error --output-on-failure -R "^InstalledNativeIpcConsumer$")
