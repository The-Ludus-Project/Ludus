add_library(ludus_gameplay_camera_physics STATIC src/collision_world_queries.cpp)
add_library(Ludus::GameplayCameraPhysics ALIAS ludus_gameplay_camera_physics)
set_target_properties(ludus_gameplay_camera_physics PROPERTIES EXPORT_NAME GameplayCameraPhysics)
target_sources(ludus_gameplay_camera_physics PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/camera/physics/collision_world_queries.hpp)
target_link_libraries(ludus_gameplay_camera_physics PUBLIC Ludus::FoundationBase Ludus::FoundationContainers
    Ludus::GameplayCamera Ludus::PhysicsCollision)
ludus_apply_project_defaults(ludus_gameplay_camera_physics)
install(TARGETS ludus_gameplay_camera_physics EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_gameplay_camera_physics_tests tests/collision_world_route_tests.cpp)
    target_link_libraries(ludus_gameplay_camera_physics_tests PRIVATE Ludus::GameplayCameraPhysics
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_camera_physics_tests)
    ludus_enable_test_exceptions(ludus_gameplay_camera_physics_tests)
    add_test(NAME ludus_gameplay_camera_physics_tests COMMAND ludus_gameplay_camera_physics_tests)
    set_tests_properties(ludus_gameplay_camera_physics_tests PROPERTIES LABELS "unit;camera;collision")
endif()
