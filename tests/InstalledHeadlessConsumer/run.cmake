# In a configured compiler environment, after building the producer:
# The consumer defaults to Ninja. Override with e.g. "-Dgenerator=Unix Makefiles".
# For the HEADLESS package, pass -Dheadless=ON to also exercise the Engine.
# cmake -Dproducer=... -Dwork=<new absolute path> -P tests/InstalledHeadlessConsumer/run.cmake
cmake_minimum_required(VERSION 3.21)
if(NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}" OR NOT EXISTS "${producer}/cmake_install.cmake")
    message(FATAL_ERROR "Supply -Dproducer=<build directory> and -Dwork=<unused absolute path>")
endif()
if(NOT generator)
    set(generator Ninja)
endif()
if(NOT config)
    set(config Release)
endif()
set(prefix "${work}/relocated")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${producer}" --config "${config}"
                --prefix "${work}/stage" COMMAND_ERROR_IS_FATAL ANY)
file(RENAME "${work}/stage" "${prefix}")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/wire.cpp"
     DESTINATION "${work}/client")
if(headless)
    file(COPY "${CMAKE_CURRENT_LIST_DIR}/engine.cpp" DESTINATION "${work}/client")
    if(WIN32)
        set(ENV{PATH} "${prefix}/bin;$ENV{PATH}")
    endif()
endif()
set(configure "${CMAKE_COMMAND}" "-Dheadless=${headless}" -G "${generator}" -S "${work}/client" "-DCMAKE_BUILD_TYPE=${config}"
              "-DCMAKE_PREFIX_PATH=${prefix}")
execute_process(COMMAND ${configure} -B "${work}/positive" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/positive" --parallel 1 --verbose COMMAND_ERROR_IS_FATAL ANY)
include("${work}/positive/paths-${config}.cmake")
execute_process(COMMAND "${program}" COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "FrameWire: padded Mono8 + range, backing identity, truncated input passed")
if(headless)
    message(STATUS "Engine: publish, import without recharge, retirement, budget refusal, recovery, shutdown passed")
endif()
file(GET_RUNTIME_DEPENDENCIES EXECUTABLES "${program}" RESOLVED_DEPENDENCIES_VAR dependencies
     DIRECTORIES "${prefix}/bin"
     PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
     POST_INCLUDE_REGEXES "/[Qq][Tt]" "/[Vv][Tt][Kk]"
     POST_EXCLUDE_REGEXES "/[Ss][Yy][Ss][Tt][Ee][Mm]32/")
foreach(dep IN LISTS dependencies)
    get_filename_component(name "${dep}" NAME)
    string(TOLOWER "${name}" name)
    if(name MATCHES "^(lib)?(qt[56]?|vtk)")
        message(FATAL_ERROR "Unexpected runtime dependency: ${dep}")
    endif()
endforeach()

# Each broken package must fail for the expected reason in a fresh CMake cache.
function(reject name pattern)
    execute_process(COMMAND ${configure} -B "${work}/${name}" RESULT_VARIABLE status
                    OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(status EQUAL 0 OR NOT error MATCHES "${pattern}")
        message(FATAL_ERROR "${name}: unexpected configure result ${status}: ${output}\n${error}")
    endif()
    message(STATUS "Rejected ${name}")
endfunction()
cmake_path(IS_PREFIX prefix "${archive}" NORMALIZE staged)
if(NOT staged)
    message(FATAL_ERROR "FrameWire archive is outside the relocated prefix: ${archive}")
endif()
file(RENAME "${archive}" "${work}/held")
reject(missing-archive "references the file")
file(RENAME "${work}/held" "${archive}")
set(contracts "${prefix}/lib/cmake/GraphicsEngineContracts")
file(RENAME "${contracts}" "${work}/held")
reject(missing-contracts "GraphicsEngineContracts")
file(RENAME "${work}/held" "${contracts}")
set(version "${contracts}/GraphicsEngineContractsConfigVersion.cmake")
file(RENAME "${version}" "${work}/held")
file(WRITE "${version}" "set(PACKAGE_VERSION 999.0.0)\nset(PACKAGE_VERSION_COMPATIBLE TRUE)\nset(PACKAGE_VERSION_EXACT FALSE)\n")
reject(wrong-version "999.0.0")
file(RENAME "${work}/held" "${version}")
