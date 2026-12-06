if(GRAPHICSENGINE_BUILD_PERF_TESTS)
    add_executable(GraphicsEngineFramePlaneBenchProducer
        tests/bench/GraphicsFramePlaneBenchProducer.cpp
        src/frameplane/GraphicsFramePlaneHost.cpp
        src/frameplane/GraphicsFramePlanePeer.cpp
        src/frameplane/GraphicsFramePlaneProtocol.cpp
        src/frameplane/GraphicsFramePlaneTypes.cpp
        src/frameplane/GraphicsPeerProcess.cpp
        src/backend/GraphicsEngine.cpp
        src/backend/GraphicsMemoryBudget.cpp
        src/backend/GraphicsSharedAllocation.cpp
        src/backend/GraphicsSharedBroker.cpp)
    target_compile_definitions(GraphicsEngineFramePlaneBenchProducer PRIVATE
        GRAPHICSENGINEFRAMEPLANE_STATIC_DEFINE GRAPHICSENGINEBACKEND_STATIC_DEFINE)
    target_include_directories(GraphicsEngineFramePlaneBenchProducer PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR}/backend ${CMAKE_CURRENT_BINARY_DIR}/frameplane)
    target_link_libraries(GraphicsEngineFramePlaneBenchProducer PRIVATE
        GraphicsEngine::Contracts GraphicsEngine::LocalIpc GraphicsEngine::FrameWire Threads::Threads)
    if(WIN32)
        target_compile_definitions(GraphicsEngineFramePlaneBenchProducer PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(GraphicsEngineFramePlaneBenchProducer PRIVATE bcrypt psapi dbghelp)
    endif()
    target_compile_features(GraphicsEngineFramePlaneBenchProducer PRIVATE cxx_std_17)
endif()
if(GRAPHICSENGINE_BUILD_PERF_TESTS)
    add_executable(GraphicsEngineFramePlaneBenchHost tests/bench/GraphicsFramePlaneBenchHost.cpp
        src/frameplane/GraphicsFramePlaneHost.cpp src/frameplane/GraphicsFramePlanePeer.cpp
        src/frameplane/GraphicsFramePlaneProtocol.cpp src/frameplane/GraphicsFramePlaneTypes.cpp
        src/frameplane/GraphicsPeerProcess.cpp src/backend/GraphicsEngine.cpp src/backend/GraphicsMemoryBudget.cpp
        src/backend/GraphicsSharedAllocation.cpp src/backend/GraphicsSharedBroker.cpp)
    target_compile_definitions(GraphicsEngineFramePlaneBenchHost PRIVATE GRAPHICSENGINEFRAMEPLANE_STATIC_DEFINE GRAPHICSENGINEBACKEND_STATIC_DEFINE)
    target_include_directories(GraphicsEngineFramePlaneBenchHost PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR}/backend ${CMAKE_CURRENT_BINARY_DIR}/frameplane)
    target_link_libraries(GraphicsEngineFramePlaneBenchHost PRIVATE GraphicsEngine::Contracts GraphicsEngine::LocalIpc GraphicsEngine::FrameWire Threads::Threads)
    if(WIN32)
        target_compile_definitions(GraphicsEngineFramePlaneBenchHost PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(GraphicsEngineFramePlaneBenchHost PRIVATE bcrypt psapi dbghelp)
    endif()
    target_compile_features(GraphicsEngineFramePlaneBenchHost PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(GraphicsEngineFramePlaneBenchHost PRIVATE /Zi)
        target_compile_options(GraphicsEngineFramePlaneBenchProducer PRIVATE /Zi)
        target_link_options(GraphicsEngineFramePlaneBenchHost PRIVATE /DEBUG)
        target_link_options(GraphicsEngineFramePlaneBenchProducer PRIVATE /DEBUG)
    elseif(CMAKE_DL_LIBS)
        target_link_libraries(GraphicsEngineFramePlaneBenchHost PRIVATE ${CMAKE_DL_LIBS})
        target_link_libraries(GraphicsEngineFramePlaneBenchProducer PRIVATE ${CMAKE_DL_LIBS})
    endif()
    add_dependencies(GraphicsEngineFramePlaneBenchHost GraphicsEngineFramePlaneBenchProducer)
endif()
if(GRAPHICSENGINE_BUILD_PERF_TESTS AND GRAPHICSENGINE_BUILD_TESTS)
    add_test(NAME GraphicsEngineFramePlaneBenchSmoke
        COMMAND ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:GraphicsEngineFramePlaneBenchHost>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/Smoke.cmake)
    set_tests_properties(GraphicsEngineFramePlaneBenchSmoke PROPERTIES
        LABELS "benchmark;smoke"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::LocalIpc>")
endif()
