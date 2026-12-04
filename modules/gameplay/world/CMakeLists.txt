add_library(ludus_gameplay_world STATIC src/action_wake_index.cpp src/entity_registry.cpp src/binding_table.cpp src/celestial_transform.cpp src/follow_waypoint_action.cpp src/tick_driver.cpp src/light_flicker.cpp)
add_library(Ludus::GameplayWorld ALIAS ludus_gameplay_world)
set_target_properties(ludus_gameplay_world PROPERTIES EXPORT_NAME GameplayWorld)
target_sources(ludus_gameplay_world PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/world/action_wake_index.h
    include/ludus/gameplay/world/entity_id.h
    include/ludus/gameplay/world/entity_registry.h
    include/ludus/gameplay/world/follow_waypoint_action.h
    include/ludus/gameplay/world/component_pool.hpp
    include/ludus/gameplay/world/binding_table.h
    include/ludus/gameplay/world/celestial_transform.hpp
    include/ludus/gameplay/world/light_flicker.h
    include/ludus/gameplay/world/status.h
    include/ludus/gameplay/world/tick_driver.h)
# World tokens and slot generations come from FoundationIdentity. The stage-4
# durable binding table (binding_table.h) also exposes the identity value types
# (PersistentObjectKey, InstanceId, SourceObjectId) in its public API, so
# FoundationIdentity is a public link. The celestial transform API exposes
# FoundationMath rotations independently of the registry headers. The tick
# driver exposes FoundationTime timestamps, durations and frame samples.
target_link_libraries(ludus_gameplay_world PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationIdentity Ludus::FoundationMath Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_gameplay_world)
install(TARGETS ludus_gameplay_world EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_gameplay_world_tests tests/world_tests.cpp tests/binding_table_tests.cpp tests/action_wake_index_tests.cpp tests/follow_waypoint_action_tests.cpp tests/tick_driver_tests.cpp tests/light_flicker_tests.cpp)
    target_link_libraries(ludus_gameplay_world_tests PRIVATE Ludus::GameplayWorld Ludus::FoundationIdentity Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_world_tests)
    ludus_enable_test_exceptions(ludus_gameplay_world_tests)
    add_test(NAME ludus_gameplay_world_tests COMMAND ludus_gameplay_world_tests)
    set_tests_properties(ludus_gameplay_world_tests PROPERTIES LABELS "unit;world")
endif()
