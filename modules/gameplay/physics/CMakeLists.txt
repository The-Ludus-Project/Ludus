add_library(ludus_gameplay_physics STATIC src/terrain_simulation.cpp src/interactive_tree.cpp src/voxel_simulation.cpp)
add_library(Ludus::GameplayPhysics ALIAS ludus_gameplay_physics)
set_target_properties(ludus_gameplay_physics PROPERTIES EXPORT_NAME GameplayPhysics)
target_sources(ludus_gameplay_physics PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/physics/interactive_tree.h
    include/ludus/gameplay/physics/terrain_simulation.h
    include/ludus/gameplay/physics/voxel_simulation.h)
target_link_libraries(ludus_gameplay_physics PUBLIC Ludus::GameplayWorld Ludus::GameplayTerrain Ludus::FoliagePages
    Ludus::ContentVoxel Ludus::PhysicsCollision Ludus::PhysicsRigid)
ludus_apply_project_defaults(ludus_gameplay_physics)
install(TARGETS ludus_gameplay_physics EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_gameplay_physics_tests tests/terrain_simulation_tests.cpp tests/interactive_tree_tests.cpp
        tests/voxel_simulation_tests.cpp
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/terrain_physics.cpp"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/voxel_physics.cpp")
    target_include_directories(ludus_gameplay_physics_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer"
        "${PROJECT_SOURCE_DIR}/modules/content/foliage_pages/tests")
    target_link_libraries(ludus_gameplay_physics_tests PRIVATE Ludus::GameplayPhysics Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_physics_tests)
    ludus_enable_test_exceptions(ludus_gameplay_physics_tests)
    add_test(NAME ludus_gameplay_physics_tests COMMAND ludus_gameplay_physics_tests)
    set_tests_properties(ludus_gameplay_physics_tests PROPERTIES LABELS "unit;physics;terrain;foliage")
endif()
