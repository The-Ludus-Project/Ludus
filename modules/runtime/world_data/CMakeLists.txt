# Ludus::WorldData: incremental host extraction of World Data records on the presentation thread
# (docs/architecture/render-graph-authoring.md#world-data-inputs, WD3) with optional expansion of entities into
# typed elements (WD11). Host bytes only. No RHI.
add_library(ludus_world_data STATIC src/authored_world_source.cpp src/declaration.cpp src/element_cache.cpp
    src/element_definition.cpp src/element_placement.cpp src/element_rows.cpp src/extraction.cpp src/failure.cpp
    src/producer.cpp
    src/session.cpp)
add_library(Ludus::WorldData ALIAS ludus_world_data)
set_target_properties(ludus_world_data PROPERTIES EXPORT_NAME WorldData)
target_sources(ludus_world_data PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/runtime/world_data/authored_world_source.hpp
          include/ludus/runtime/world_data/elements.hpp
          include/ludus/runtime/world_data/session.hpp
          include/ludus/runtime/world_data/source.hpp)
target_link_libraries(ludus_world_data
    PUBLIC Ludus::ContentIdentity Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationParsingJson
           Ludus::RenderCallbacks Ludus::RenderScriptStaging Ludus::RenderVariables
    PRIVATE Ludus::FoundationHash)
ludus_apply_project_defaults(ludus_world_data)
install(TARGETS ludus_world_data EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Catch2 3 REQUIRED CONFIG)
    # The host Worlds that the extraction and publication tests share.
    add_library(ludus_world_data_shared_tests OBJECT tests/fence_world.cpp tests/knife_world.cpp)
    target_include_directories(ludus_world_data_shared_tests INTERFACE tests)
    target_link_libraries(ludus_world_data_shared_tests PUBLIC Ludus::WorldData PRIVATE Catch2::Catch2)
    ludus_apply_project_defaults(ludus_world_data_shared_tests)
    ludus_enable_test_exceptions(ludus_world_data_shared_tests)
    ludus_add_world_data_producer(ludus_world_distance SCHEMA tests/distance.json SOURCE tests/distance.cpp PREVIEW)
    add_executable(ludus_world_data_tests tests/element_loop_tests.cpp tests/element_tests.cpp
        tests/host_loop_tests.cpp tests/producer_tests.cpp tests/session_tests.cpp)
    target_link_libraries(ludus_world_data_tests PRIVATE ludus_world_data_shared_tests ludus_world_distance Ludus::GameplayWorld
        Ludus::FoundationMemory Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_data_tests)
    ludus_enable_test_exceptions(ludus_world_data_tests)
    add_test(NAME ludus_world_data_tests COMMAND ludus_world_data_tests)
    set_tests_properties(ludus_world_data_tests PROPERTIES TIMEOUT 60 LABELS "unit;runtime")
endif()
