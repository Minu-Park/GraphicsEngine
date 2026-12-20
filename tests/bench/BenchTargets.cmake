if(GRAPHICSENGINE_BUILD_PERF_TESTS)
    add_executable(GraphicsEngineFramePlaneBenchProducer tests/bench/GraphicsFramePlaneBenchProducer.cpp)
    add_executable(GraphicsEngineFramePlaneBenchHost tests/bench/GraphicsFramePlaneBenchHost.cpp)
    foreach(target GraphicsEngineFramePlaneBenchProducer GraphicsEngineFramePlaneBenchHost)
        graphicsengine_embed_native_transport_for_allocation_probe(${target})
        target_link_libraries(${target} PRIVATE Qt6::Core)
        target_compile_features(${target} PRIVATE cxx_std_17)
        if(WIN32)
            target_link_libraries(${target} PRIVATE psapi dbghelp)
        endif()
        if(MSVC)
            target_compile_options(${target} PRIVATE /Zi)
            target_link_options(${target} PRIVATE /DEBUG)
        elseif(CMAKE_DL_LIBS)
            target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endforeach()
    add_dependencies(GraphicsEngineFramePlaneBenchHost GraphicsEngineFramePlaneBenchProducer)

    if(GRAPHICSENGINE_BUILD_TESTS)
        add_test(NAME GraphicsEngineFramePlaneBenchSmoke
            COMMAND ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:GraphicsEngineFramePlaneBenchHost>
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/Smoke.cmake)
        set_tests_properties(GraphicsEngineFramePlaneBenchSmoke PROPERTIES
            LABELS "benchmark;smoke"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()
