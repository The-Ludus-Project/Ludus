cmake_minimum_required(VERSION 3.29)
project(LudusSdkUnlockReplay LANGUAGES CXX)

find_package(Ludus REQUIRED CONFIG COMPONENTS Behavior GameplayWorld FoundationContainers)
ludus_cook_behaviors(NAME gameplay_unlock CONTRACT contract.json PACKAGE package.json)
add_executable(ludus_gameplay_unlock_replay replay.cpp)
add_dependencies(ludus_gameplay_unlock_replay gameplay_unlock_cook)
# Reuse the game's G1 command machinery. All engine headers come from the installed SDK.
target_include_directories(ludus_gameplay_unlock_replay PRIVATE
    "${gameplay_unlock_DIRECTORY}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../../apps/world_demo")
target_link_libraries(ludus_gameplay_unlock_replay PRIVATE
    Ludus::Behavior Ludus::GameplayWorld Ludus::FoundationContainers)
ludus_apply_app_policy(ludus_gameplay_unlock_replay)
set_target_properties(ludus_gameplay_unlock_replay PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_gameplay_unlock_replay PRIVATE
    "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Werror>")

enable_testing()
add_test(NAME ludus_gameplay_unlock_replay COMMAND ludus_gameplay_unlock_replay)
set_tests_properties(ludus_gameplay_unlock_replay PROPERTIES LABELS "gameplay;behavior" TIMEOUT 30)
