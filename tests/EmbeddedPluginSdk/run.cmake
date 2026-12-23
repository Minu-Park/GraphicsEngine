# A host adds GraphicsEngine to its build and installs the frame types into its own SDK.
# Checks what is installed, then builds a separate consumer against the relocated SDK.
cmake_minimum_required(VERSION 3.21)

if(NOT config)
    set(config Release)
endif()

set(fixture "${CMAKE_CURRENT_LIST_DIR}")
set(ge_source "${fixture}/../..")
set(build "${work}/build")
set(prefix "${work}/prefix")
set(relocated "${work}/relocated sdk")
file(MAKE_DIRECTORY "${work}")
# Use new directories so previous results cannot satisfy the assertions.
file(REMOVE_RECURSE "${prefix}" "${relocated}" "${work}/standalone" "${work}/unnamed" "${work}/consumer")

function(run)
    execute_process(COMMAND ${ARGN} COMMAND_ERROR_IS_FATAL ANY)
endfunction()
set(generator_options -G "${generator}" "-DCMAKE_BUILD_TYPE=${config}")
if(generator_platform)
    list(APPEND generator_options -A "${generator_platform}")
endif()
if(generator_toolset)
    list(APPEND generator_options -T "${generator_toolset}")
endif()

run("${CMAKE_COMMAND}" ${generator_options} -S "${fixture}" -B "${build}" "-Dge_source=${ge_source}")
run("${CMAKE_COMMAND}" --install "${build}" --config "${config}" --component PluginSDK --prefix "${prefix}")

# The package holds the frame types and its own CMake files, nothing else.
file(GLOB_RECURSE expected RELATIVE "${ge_source}" "${ge_source}/include/*")
foreach(name IN ITEMS Config ConfigVersion Targets)
    list(APPEND expected "lib/cmake/GraphicsEngine/GraphicsEngine${name}.cmake")
endforeach()
list(SORT expected)
function(expect_package installed_prefix)
    file(GLOB_RECURSE installed RELATIVE "${installed_prefix}" "${installed_prefix}/*")
    list(SORT installed)
    if(NOT installed STREQUAL expected)
        message(FATAL_ERROR "Unexpected package in ${installed_prefix}:\n${installed}\nexpected:\n${expected}")
    endif()
endfunction()
expect_package("${prefix}")

# A standalone build installs the same package.
run("${CMAKE_COMMAND}" --install "${standalone}" --config "${config}" --component PluginSDK
    --prefix "${work}/standalone")
expect_package("${work}/standalone")

# A host that does not ask for the component gets nothing in its own install.
run("${CMAKE_COMMAND}" --install "${build}" --config "${config}" --prefix "${work}/unnamed")
file(GLOB_RECURSE unrequested "${work}/unnamed/*")
if(unrequested)
    message(FATAL_ERROR "GraphicsEngine added files to a plain host install: ${unrequested}")
endif()

file(RENAME "${prefix}" "${relocated}")
run("${CMAKE_COMMAND}" ${generator_options} -S "${fixture}/consumer" -B "${work}/consumer" "-Dprefix=${relocated}")
run("${CMAKE_COMMAND}" --build "${work}/consumer" --config "${config}" --parallel 2)
run("${CMAKE_CTEST_COMMAND}" --test-dir "${work}/consumer" -C "${config}" --no-tests=error --output-on-failure)
