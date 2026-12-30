# Ludus::WorldDataPublication: coherent GPU versions of World Data across frames in flight
# (docs/architecture/render-graph-authoring.md#publish-a-consistent-render, WD4).
add_library(ludus_world_data_publication STATIC src/buffer_pool.cpp src/publisher.cpp src/row_ranges.cpp
    src/snapshot.cpp src/stream.cpp)
add_library(Ludus::WorldDataPublication ALIAS ludus_world_data_publication)
set_target_properties(ludus_world_data_publication PROPERTIES EXPORT_NAME WorldDataPublication)
target_sources(ludus_world_data_publication PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/runtime/world_data_publication/publisher.hpp
          include/ludus/runtime/world_data_publication/snapshot.hpp)
target_link_libraries(ludus_world_data_publication
    PUBLIC Ludus::FoundationContainers Ludus::FoundationMemory Ludus::GraphicsRhi Ludus::GraphicsRenderer Ludus::WorldData
    PRIVATE Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_world_data_publication)
install(TARGETS ludus_world_data_publication EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Catch2 3 REQUIRED CONFIG)
    # The RHI reference backend completes transfers and frames when a test says so. No GPU is needed.
    add_executable(ludus_world_data_publication_tests tests/publication_fixture.cpp tests/publisher_tests.cpp
        tests/publication_failure_tests.cpp tests/publication_sequence_tests.cpp tests/row_ranges_tests.cpp
        tests/session_publication_tests.cpp tests/contour_publication_tests.cpp)
    target_include_directories(ludus_world_data_publication_tests PRIVATE src
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer"
        "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src" "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/tests")
    target_link_libraries(ludus_world_data_publication_tests PRIVATE Ludus::WorldDataPublication Ludus::WorldBoundaries
        ludus_rhi_reference_backend ludus_rhi_reference_device ludus_world_data_shared_tests Ludus::GameplayWorld
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_data_publication_tests)
    ludus_enable_test_exceptions(ludus_world_data_publication_tests)
    add_test(NAME ludus_world_data_publication_tests COMMAND ludus_world_data_publication_tests)
    set_tests_properties(ludus_world_data_publication_tests PROPERTIES TIMEOUT 60 LABELS "unit;runtime;rhi")

    # The same fixture runs against the installed SDK (tests/sdk_consumer/raster).
    if(LUDUS_SLANG_COMPILER AND (APPLE OR WIN32 OR LUDUS_SPIRV_VALIDATOR))
        include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/world_data_publication.cmake")
        ludus_add_world_data_publication_consumer(ludus_world_data_publication_consumer)
        ludus_apply_project_defaults(ludus_world_data_publication_consumer)
    endif()
endif()
