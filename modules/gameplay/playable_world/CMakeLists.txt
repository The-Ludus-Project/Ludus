# Decoder for the cooked first-person playable World (.luplay). The first-person player, the
# Editor's preparation tests and hosted Play read prepared content through this one owner
# (docs/architecture/playable-world-workflow.md#prepare-a-first-person-world-snapshot).
add_library(ludus_gameplay_playable_world STATIC
    src/foliage_stream.cpp src/foliage_frame.cpp src/foliage_contact.cpp src/world_traversal.cpp
    src/playable_clouds.cpp src/playable_rain.cpp src/playable_snapshot.cpp src/playable_lighting.cpp
    src/playable_voxel.cpp)
add_library(Ludus::GameplayPlayableWorld ALIAS ludus_gameplay_playable_world)
set_target_properties(ludus_gameplay_playable_world PROPERTIES EXPORT_NAME GameplayPlayableWorld)
target_sources(ludus_gameplay_playable_world PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/playable_world/world_traversal.h
    include/ludus/gameplay/playable_world/foliage_stream.h
    include/ludus/gameplay/playable_world/playable_clouds.h
    include/ludus/gameplay/playable_world/playable_lighting.h
    include/ludus/gameplay/playable_world/playable_rain.h
    include/ludus/gameplay/playable_world/playable_resource_keys.h
    include/ludus/gameplay/playable_world/playable_snapshot.h
    include/ludus/gameplay/playable_world/playable_voxel.h)
# The decoded snapshot exposes renderer atmosphere and lighting descriptions by value.
target_link_libraries(ludus_gameplay_playable_world
    PUBLIC Ludus::WorldCells Ludus::FoliagePages Ludus::GameplayTerrain Ludus::GameplayPhysics Ludus::GameplayCamera Ludus::FoundationParsingJson Ludus::Resources Ludus::GameplayWeather
           Ludus::GameplayWorld Ludus::SceneFormat Ludus::ContentAmbience Ludus::ContentVoxel "$<COMPILE_ONLY:Ludus::GraphicsRenderer>"
    PRIVATE Ludus::GraphicsRenderer Ludus::Content)
ludus_apply_project_defaults(ludus_gameplay_playable_world)
install(TARGETS ludus_gameplay_playable_world EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING AND NOT EMSCRIPTEN)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/world_traversal" world_traversal)
    # This test replaces the global allocation functions. Sanitizer runtimes replace them too, and the MSVC CRT
    # has no aligned_alloc, so those builds rely on the replay.
    if(NOT MSVC AND NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
        add_executable(ludus_world_traversal_allocation_tests tests/world_traversal_allocation_tests.cpp
            $<TARGET_OBJECTS:ludus_world_traversal_products>)
        target_include_directories(ludus_world_traversal_allocation_tests PRIVATE
            "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/world_traversal")
        target_link_libraries(ludus_world_traversal_allocation_tests PRIVATE Ludus::GameplayPlayableWorld
            Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_world_traversal_allocation_tests)
        ludus_enable_test_exceptions(ludus_world_traversal_allocation_tests)
        add_test(NAME ludus_world_traversal_allocation_tests COMMAND ludus_world_traversal_allocation_tests)
        set_tests_properties(ludus_world_traversal_allocation_tests PROPERTIES LABELS "unit;world;terrain;alloc"
            TIMEOUT 60)
    endif()
endif()
