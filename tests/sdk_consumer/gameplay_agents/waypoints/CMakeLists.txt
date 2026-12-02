cmake_minimum_required(VERSION 3.29)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(LudusSdkWaypointReplay LANGUAGES CXX)
    find_package(Ludus REQUIRED CONFIG COMPONENTS GameplayWorld PhysicsCollision FoundationLogging FoundationTime)
    enable_testing()
endif()

add_executable(ludus_gameplay_waypoint_replay replay.cpp)
target_link_libraries(ludus_gameplay_waypoint_replay PRIVATE
    Ludus::GameplayWorld Ludus::PhysicsCollision Ludus::FoundationLogging Ludus::FoundationTime)
ludus_apply_app_policy(ludus_gameplay_waypoint_replay)
set_target_properties(ludus_gameplay_waypoint_replay PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_gameplay_waypoint_replay PRIVATE
    "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Werror>")
add_test(NAME ludus_gameplay_waypoint_replay COMMAND ludus_gameplay_waypoint_replay)
set_tests_properties(ludus_gameplay_waypoint_replay PROPERTIES LABELS "gameplay;world" TIMEOUT 30)
