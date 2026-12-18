cmake_minimum_required(VERSION 3.21)

foreach(prefix IN ITEMS static_prefix shared_prefix)
    if(NOT EXISTS "${${prefix}}/lib/cmake/GraphicsEngineNativeIpc/GraphicsEngineNativeIpcConfig.cmake")
        message(FATAL_ERROR "Pass -D${prefix}=<a relocated NativeIpc installation>.")
    endif()
    file(REAL_PATH "${${prefix}}" "${prefix}")
endforeach()
if(static_prefix STREQUAL shared_prefix OR NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}")
    message(FATAL_ERROR "Use distinct static/shared installations and a fresh work directory.")
endif()
if(NOT generator)
    set(generator Ninja)
endif()
file(STRINGS "${static_prefix}/lib/cmake/GraphicsEngineNativeIpc/GraphicsEngineNativeIpcConfigVersion.cmake"
    version_entry REGEX "^set\\(PACKAGE_VERSION \"[0-9]+[.][0-9]+[.][0-9]+\"\\)" LIMIT_COUNT 1)
if(NOT version_entry MATCHES "^set\\(PACKAGE_VERSION \"([0-9]+[.][0-9]+[.][0-9]+)\"\\)")
    message(FATAL_ERROR "Could not read the static SDK version.")
endif()
set(sdk_version "${CMAKE_MATCH_1}")
file(MAKE_DIRECTORY "${work}/source")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
    DESTINATION "${work}/source")
file(COPY "${static_prefix}/" DESTINATION "${work}/separate-static")
file(COPY "${static_prefix}/" DESTINATION "${work}/nested-static")
file(COPY "${static_prefix}/" DESTINATION "${work}/nested-static/other-prefix")

function(check_configuration name native engine preload expected)
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/${name}"
        -G "${generator}" -DCMAKE_BUILD_TYPE=Release "-Dsdk_version=${sdk_version}"
        "-DGraphicsEngineNativeIpc_DIR=${native}/lib/cmake/GraphicsEngineNativeIpc"
        "-DGraphicsEngineEngine_DIR=${engine}/lib/cmake/GraphicsEngineEngine"
        "-Dload_engine_first=${preload}"
        -DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON -DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON
        -DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON
        -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    file(WRITE "${work}/${name}.log" "${output}${errors}")
    if(expected STREQUAL "success")
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "${name}: same-installation configuration failed:\n${output}${errors}")
        endif()
    elseif(result EQUAL 0 OR NOT errors MATCHES "${expected}")
        message(FATAL_ERROR "${name}: expected '${expected}':\n${output}${errors}")
    endif()
    message(STATUS "${name}: ${expected}")
endfunction()

check_configuration("static-same-prefix" "${static_prefix}" "${static_prefix}" ON "success")
check_configuration("shared-same-prefix" "${shared_prefix}" "${shared_prefix}" ON "success")
check_configuration("shared-with-preloaded-static" "${shared_prefix}" "${static_prefix}" ON "library type mismatch")
check_configuration("static-with-cached-shared" "${static_prefix}" "${shared_prefix}" OFF "library type mismatch")
check_configuration("static-with-other-static-import" "${static_prefix}" "${work}/separate-static" ON "prefix mismatch")
check_configuration("static-with-other-static-cache" "${static_prefix}" "${work}/separate-static" OFF "prefix mismatch")
check_configuration("static-with-nested-static-cache" "${work}/nested-static" "${work}/nested-static/other-prefix" OFF "prefix mismatch")
