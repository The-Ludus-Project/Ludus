add_library(ludus_gameplay_terrain STATIC src/terrain_stream.cpp src/regional_terrain.cpp)
add_library(Ludus::GameplayTerrain ALIAS ludus_gameplay_terrain)
set_target_properties(ludus_gameplay_terrain PROPERTIES EXPORT_NAME GameplayTerrain)
target_sources(ludus_gameplay_terrain PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/terrain/terrain_stream.h
    include/ludus/gameplay/terrain/regional_terrain.h)
target_link_libraries(ludus_gameplay_terrain PUBLIC Ludus::ContentTerrain Ludus::PhysicsCollision
    PRIVATE Ludus::FoundationIdentity Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_gameplay_terrain)
install(TARGETS ludus_gameplay_terrain EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_library(ludus_terrain_stream_route STATIC "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/terrain_stream_route.cpp")
    target_include_directories(ludus_terrain_stream_route PUBLIC "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_link_libraries(ludus_terrain_stream_route PUBLIC Ludus::GameplayTerrain Ludus::GraphicsTerrain
        PRIVATE Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationStrings ludus_test_files)
    ludus_apply_project_defaults(ludus_terrain_stream_route)
    add_executable(ludus_gameplay_terrain_tests tests/terrain_stream_tests.cpp tests/regional_terrain_tests.cpp)
    target_link_libraries(ludus_gameplay_terrain_tests PRIVATE ludus_terrain_stream_route Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_terrain_tests)
    ludus_enable_test_exceptions(ludus_gameplay_terrain_tests)
    add_test(NAME ludus_gameplay_terrain_tests COMMAND ludus_gameplay_terrain_tests)
    set_tests_properties(ludus_gameplay_terrain_tests PROPERTIES LABELS "unit;terrain;collision" TIMEOUT 120)
endif()
