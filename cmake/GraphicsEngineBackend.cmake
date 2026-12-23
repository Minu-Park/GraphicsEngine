# All renderer and headless profiles share the native Engine and storage binding.
include(GenerateExportHeader)

if(GRAPHICSENGINE_BUILD_SHARED)
    set(GRAPHICSENGINE_BACKEND_LIBRARY_TYPE SHARED)
else()
    set(GRAPHICSENGINE_BACKEND_LIBRARY_TYPE STATIC)
endif()

# CPU algorithms consume the inline context contract, not the arena implementation.
add_library(GraphicsEngineCpu ${GRAPHICSENGINE_BACKEND_LIBRARY_TYPE}
    src/data/GraphicsCpuProcessing.cpp
    src/data/GraphicsCpuProcessing.h
    src/engine/analysis/GraphicsStatisticsAccumulator.h
    src/engine/analysis/HistogramBinMode.h
    src/engine/analysis/HistogramBinPlan.cpp
    src/engine/analysis/HistogramBinPlan.h)
add_library(GraphicsEngine::Cpu ALIAS GraphicsEngineCpu)
generate_export_header(GraphicsEngineCpu
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/cpu/GraphicsEngineCpuExport.h")
target_sources(GraphicsEngineCpu PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cpu/GraphicsEngineCpuExport.h")
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuRangeProfile.cpp src/data/GraphicsCpuRangeProfile.h)
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuImageProfile.cpp src/data/GraphicsCpuImageProfile.h)
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuProjection.cpp src/data/GraphicsCpuProjection.h)
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuHistogram.cpp src/data/GraphicsCpuHistogram.h)
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuUnpack.cpp src/data/GraphicsCpuUnpack.h)
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuBayer.cpp src/data/GraphicsCpuBayer.h)
target_sources(GraphicsEngineCpu PRIVATE src/data/GraphicsCpuColorDecode.cpp src/data/GraphicsCpuColorDecode.h)
if(NOT GRAPHICSENGINE_BUILD_SHARED)
    target_compile_definitions(GraphicsEngineCpu PUBLIC GRAPHICSENGINECPU_STATIC_DEFINE)
    # Static CPU can be linked by a shared consumer.
    set_target_properties(GraphicsEngineCpu PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
set_target_properties(GraphicsEngineCpu PROPERTIES
    EXPORT_NAME Cpu
    VERSION ${PROJECT_VERSION}
    AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_compile_features(GraphicsEngineCpu PUBLIC cxx_std_17)
target_include_directories(GraphicsEngineCpu PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/cpu>
    $<INSTALL_INTERFACE:include/GraphicsEngine>
    $<INSTALL_INTERFACE:include/GraphicsEngine/data>)
target_link_libraries(GraphicsEngineCpu PUBLIC GraphicsEngine::Contracts)
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineCpu)

# Preserve the ordinary renderer install footprint. Explicit Engine SDK
# consumers install the existing sibling CpuSDK as well.
if(GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT" AND NOT GRAPHICSENGINE_BUILD_WORKBENCH)
    set(_ge_native_install_scope EXCLUDE_FROM_ALL)
else()
    unset(_ge_native_install_scope)
endif()
set(_ge_cpu_install COMPONENT CpuSDK ${_ge_native_install_scope})
install(FILES src/data/GraphicsCpuProcessing.h src/data/GraphicsCpuRangeProfile.h
    src/data/GraphicsCpuImageProfile.h src/data/GraphicsCpuProjection.h
    "${CMAKE_CURRENT_BINARY_DIR}/cpu/GraphicsEngineCpuExport.h"
    DESTINATION include/GraphicsEngine/data ${_ge_cpu_install})
install(FILES src/data/GraphicsCpuUnpack.h
    DESTINATION include/GraphicsEngine/data ${_ge_cpu_install})
install(FILES src/data/GraphicsCpuHistogram.h src/data/GraphicsCpuBayer.h
    DESTINATION include/GraphicsEngine/data ${_ge_cpu_install})
install(FILES src/data/GraphicsCpuColorDecode.h
    DESTINATION include/GraphicsEngine/data ${_ge_cpu_install})
install(FILES src/engine/analysis/HistogramBinMode.h src/engine/analysis/HistogramBinPlan.h
    DESTINATION include/GraphicsEngine/engine/analysis ${_ge_cpu_install})
install(TARGETS GraphicsEngineCpu EXPORT GraphicsEngineCpuTargets
    ARCHIVE DESTINATION lib ${_ge_cpu_install}
    LIBRARY DESTINATION lib ${_ge_cpu_install}
    RUNTIME DESTINATION bin ${_ge_cpu_install})
install(EXPORT GraphicsEngineCpuTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngineCpu ${_ge_cpu_install})
configure_package_config_file(cmake/GraphicsEngineCpuConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineCpuConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngineCpu)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineCpuConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineCpuConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineCpuConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngineCpu ${_ge_cpu_install})

set(_ge_backend_sources
    src/backend/GraphicsEngine.cpp
    src/backend/GraphicsMemoryBudget.cpp
    src/backend/GraphicsEngine.h
    src/backend/GraphicsOpenAddressedTable.h
    src/backend/GraphicsSharedAllocation.cpp
    src/backend/GraphicsSharedAllocation.h
    src/backend/GraphicsSharedBroker.cpp
    src/backend/GraphicsSharedBroker.h
    src/backend/ManagedArenaBlock.h
    src/ipc/NativeSharedRegion.cpp
    src/ipc/RegionDescriptor.cpp
)
add_library(GraphicsEngineBackend ${GRAPHICSENGINE_BACKEND_LIBRARY_TYPE} ${_ge_backend_sources})
add_library(GraphicsEngine::Engine ALIAS GraphicsEngineBackend)
generate_export_header(GraphicsEngineBackend
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/backend/GraphicsEngineBackendExport.h")
target_sources(GraphicsEngineBackend PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/backend/GraphicsEngineBackendExport.h")
if(NOT GRAPHICSENGINE_BUILD_SHARED)
    target_compile_definitions(GraphicsEngineBackend PUBLIC GRAPHICSENGINEBACKEND_STATIC_DEFINE)
endif()
if(WIN32)
    target_compile_definitions(GraphicsEngineBackend PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(GRAPHICSENGINE_BUILD_TESTS)
    target_sources(GraphicsEngineBackend PRIVATE src/backend/GraphicsEngineTestHooks.h)
    target_compile_definitions(GraphicsEngineBackend PRIVATE GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS)
endif()
set_target_properties(GraphicsEngineBackend PROPERTIES
    EXPORT_NAME Engine
    VERSION ${PROJECT_VERSION}
    AUTOMOC OFF
    AUTORCC OFF
    AUTOUIC OFF
)
target_compile_features(GraphicsEngineBackend PUBLIC cxx_std_17)
target_include_directories(GraphicsEngineBackend
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/backend>
        $<INSTALL_INTERFACE:include/GraphicsEngine>
        $<INSTALL_INTERFACE:include/GraphicsEngine/backend>
)
target_link_libraries(GraphicsEngineBackend
    PUBLIC
        GraphicsEngine::Contracts
        Threads::Threads
)
# A same-version NativeIpc SDK must not bind an old Qt Engine.
set_property(TARGET GraphicsEngineBackend APPEND PROPERTY
    COMPATIBLE_INTERFACE_STRING GRAPHICSENGINE_ENGINE_BACKING)
set_property(TARGET GraphicsEngineBackend PROPERTY INTERFACE_GRAPHICSENGINE_ENGINE_BACKING native)
if(UNIX AND NOT APPLE)
    target_link_libraries(GraphicsEngineBackend PRIVATE rt)
endif()
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineBackend)
set(_ge_engine_install COMPONENT EngineSDK ${_ge_native_install_scope})
install(FILES
    src/backend/GraphicsEngine.h
    "${CMAKE_CURRENT_BINARY_DIR}/backend/GraphicsEngineBackendExport.h"
    DESTINATION "include/GraphicsEngine/backend" ${_ge_engine_install})
install(FILES src/engine/GraphicsFrameImport.h
    DESTINATION "include/GraphicsEngine/engine" ${_ge_engine_install})
install(TARGETS GraphicsEngineBackend EXPORT GraphicsEngineEngineTargets
    ARCHIVE DESTINATION lib ${_ge_engine_install}
    LIBRARY DESTINATION lib ${_ge_engine_install}
    RUNTIME DESTINATION bin ${_ge_engine_install})
install(EXPORT GraphicsEngineEngineTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngineEngine ${_ge_engine_install})
configure_package_config_file(cmake/GraphicsEngineEngineConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineEngineConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngineEngine)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineEngineConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineEngineConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineEngineConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngineEngine ${_ge_engine_install})

# Keep the standalone packet beside Contracts where already supported. An
# embedded DEFAULT PluginSDK exports Contracts only, but its explicit
# EngineSDK must still install the RenderInput dependency of EngineConfig.
if(GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT" AND NOT PROJECT_IS_TOP_LEVEL)
    set(_ge_render_input_install ${_ge_engine_install})
else()
    set(_ge_render_input_install ${_ge_contract_install})
endif()
install(FILES src/data/GraphicsRenderSource.h
    DESTINATION include/GraphicsEngine/data ${_ge_render_input_install})
install(TARGETS GraphicsEngineRenderInput EXPORT GraphicsEngineRenderInputTargets ${_ge_render_input_install})
install(EXPORT GraphicsEngineRenderInputTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngineRenderInput ${_ge_render_input_install})
configure_package_config_file(cmake/GraphicsEngineRenderInputConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngineRenderInput)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngineRenderInput ${_ge_render_input_install})

if(GRAPHICSENGINE_BUILD_TESTS)
    add_executable(GraphicsEngineCpuProcessingTests tests/GraphicsCpuProcessingTests.cpp)
    target_sources(GraphicsEngineCpuProcessingTests PRIVATE tests/GraphicsCpuUnpackTests.cpp)
    set_target_properties(GraphicsEngineCpuProcessingTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineCpuProcessingTests PRIVATE GraphicsEngine::Cpu GraphicsEngine::Engine)
    add_test(NAME GraphicsEngineCpuProcessingTests COMMAND GraphicsEngineCpuProcessingTests)
    target_sources(GraphicsEngineCpuProcessingTests PRIVATE tests/GraphicsCpuColorDecodeTests.cpp)

    add_executable(GraphicsEngineCpuRangeProfileTests tests/GraphicsCpuRangeProfileTests.cpp)
    set_target_properties(GraphicsEngineCpuRangeProfileTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineCpuRangeProfileTests PRIVATE GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineCpuRangeProfileTests COMMAND GraphicsEngineCpuRangeProfileTests)

    add_executable(GraphicsEngineCpuImageProfileTests tests/GraphicsCpuImageProfileTests.cpp)
    set_target_properties(GraphicsEngineCpuImageProfileTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineCpuImageProfileTests PRIVATE GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineCpuImageProfileTests COMMAND GraphicsEngineCpuImageProfileTests)

    add_executable(GraphicsEngineCpuProjectionTests tests/GraphicsCpuProjectionTests.cpp)
    set_target_properties(GraphicsEngineCpuProjectionTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineCpuProjectionTests PRIVATE GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineCpuProjectionTests COMMAND GraphicsEngineCpuProjectionTests)

    add_executable(GraphicsEngineCpuHistogramTests tests/GraphicsCpuHistogramTests.cpp)
    set_target_properties(GraphicsEngineCpuHistogramTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineCpuHistogramTests PRIVATE GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineCpuHistogramTests COMMAND GraphicsEngineCpuHistogramTests)

    add_executable(GraphicsEngineNativeHistogramTests tests/GraphicsNativeHistogramTests.cpp)
    set_target_properties(GraphicsEngineNativeHistogramTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineNativeHistogramTests PRIVATE GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineNativeHistogramTests COMMAND GraphicsEngineNativeHistogramTests)

    add_executable(GraphicsFrameSliceTests tests/GraphicsFrameSliceTests.cpp)
    target_link_libraries(GraphicsFrameSliceTests PRIVATE GraphicsEngine::Contracts GraphicsEngine::Engine)
    target_compile_features(GraphicsFrameSliceTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsFrameSliceTests COMMAND GraphicsFrameSliceTests)
    add_executable(GraphicsEngineBackendTests
        tests/GraphicsEngineBackendTests.cpp
    )
    set_target_properties(GraphicsEngineBackendTests PROPERTIES
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_link_libraries(GraphicsEngineBackendTests PRIVATE GraphicsEngine::Engine Threads::Threads)
    target_compile_definitions(GraphicsEngineBackendTests PRIVATE GRAPHICSENGINE_NATIVE_BACKING
        GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS)
    add_executable(GraphicsEngineNativeSharedRegionTests tests/GraphicsNativeSharedRegionTests.cpp)
    target_compile_definitions(GraphicsEngineNativeSharedRegionTests PRIVATE GRAPHICSENGINE_NATIVE_BACKING)
    target_link_libraries(GraphicsEngineNativeSharedRegionTests PRIVATE GraphicsEngine::Engine)
    add_test(NAME GraphicsEngineNativeSharedRegionTests COMMAND GraphicsEngineNativeSharedRegionTests)
    target_compile_features(GraphicsEngineBackendTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineBackendTests
        COMMAND GraphicsEngineBackendTests)

    # Compile GraphicsEngine.cpp, GraphicsSharedAllocation.cpp, and GraphicsSharedBroker.cpp directly
    # into this executable so global operator new interposition observes every allocation across macOS/Windows.
    add_executable(GraphicsEngineBackendZeroAllocTests
        tests/GraphicsEngineBackendZeroAllocTests.cpp
        ${_ge_backend_sources}
    )
    set_target_properties(GraphicsEngineBackendZeroAllocTests PROPERTIES
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_compile_definitions(GraphicsEngineBackendZeroAllocTests PRIVATE
        GRAPHICSENGINEBACKEND_STATIC_DEFINE
        GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    )
    target_include_directories(GraphicsEngineBackendZeroAllocTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/backend
    )
    target_link_libraries(GraphicsEngineBackendZeroAllocTests PRIVATE GraphicsEngine::Contracts Threads::Threads)
    target_compile_definitions(GraphicsEngineBackendZeroAllocTests PRIVATE GRAPHICSENGINE_NATIVE_BACKING)
    if(UNIX AND NOT APPLE)
        target_link_libraries(GraphicsEngineBackendZeroAllocTests PRIVATE rt)
    endif()
    target_compile_features(GraphicsEngineBackendZeroAllocTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineBackendZeroAllocTests
        COMMAND GraphicsEngineBackendZeroAllocTests)
endif()
