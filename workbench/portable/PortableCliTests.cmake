# Exercise the real Engine-backed CLI. Image digests are independent, fixed
# P6 oracles computed from logical fixture samples (including both halves).
file(MAKE_DIRECTORY "${PROOF_ROOT}" "${PROOF_ROOT}/last")
foreach(dir IN ITEMS "${PROOF_ROOT}" "${PROOF_ROOT}/last")
    file(REMOVE "${dir}/image.ppm" "${dir}/range.ppm" "${dir}/composition.ppm")
endforeach()
execute_process(COMMAND "${WORKBENCH}" "${PROOF_ROOT}" 0 5
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT result STREQUAL "0" OR NOT output MATCHES "image and range generation 5 sequence 0; composition samples 31234")
    message(FATAL_ERROR "Portable CLI failed (${result}): ${output}${error}")
endif()
file(SHA256 "${PROOF_ROOT}/image.ppm" image)
file(SHA256 "${PROOF_ROOT}/composition.ppm" composite)
if(NOT image STREQUAL "bfaee035665d2d54246242b1e21aee57b3ecc016e47302cf951e1626a24801de"
   OR NOT composite STREQUAL "9c85d5d488e332d6a0c0822d955b1e95c9863dc2bc3b3293b1331041096d1332")
    message(FATAL_ERROR "Portable Image/Composite bytes changed: ${image} / ${composite}")
endif()
file(READ "${PROOF_ROOT}/range.ppm" range_header LIMIT 15 HEX)
file(SIZE "${PROOF_ROOT}/range.ppm" range_size)
if(NOT range_header STREQUAL "50360a343830203336300a3235350a" OR NOT range_size EQUAL 518415)
    message(FATAL_ERROR "Portable Range is not a full 480 x 360 P6 projection")
endif()

execute_process(COMMAND "${WORKBENCH}" "${PROOF_ROOT}/last" 18446744073709551615 5
    RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result STREQUAL "2" OR NOT error MATCHES "no adjacent sequence"
   OR EXISTS "${PROOF_ROOT}/last/image.ppm"
   OR EXISTS "${PROOF_ROOT}/last/range.ppm"
   OR EXISTS "${PROOF_ROOT}/last/composition.ppm")
    message(FATAL_ERROR "Last-sequence overflow did not fail cleanly (${result}): ${error}")
endif()
execute_process(COMMAND "${WORKBENCH}" "${PROOF_ROOT}/last" 18446744073709551614 5
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT result STREQUAL "0" OR NOT output MATCHES "sequence 18446744073709551614; composition samples 31234"
   OR NOT EXISTS "${PROOF_ROOT}/last/composition.ppm")
    message(FATAL_ERROR "Penultimate sequence should compose without overflow (${result}): ${output}${error}")
endif()
