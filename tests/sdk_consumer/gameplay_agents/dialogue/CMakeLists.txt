cmake_minimum_required(VERSION 3.29)
project(LudusSdkDialogueReplay LANGUAGES CXX)

find_package(Ludus REQUIRED CONFIG COMPONENTS Behavior FoundationParsingJson GameplayCamera GameplayWorld)
# Embed the authored fixture as bytes. The replay decodes and validates the document at runtime.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dolomites.json" dialogue_json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dolomites.json")
configure_file(dialogue_data.h.in dialogue_data.h @ONLY)

add_executable(ludus_gameplay_dialogue_replay replay.cpp authored_dialogue.cpp)
target_include_directories(ludus_gameplay_dialogue_replay PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../../apps/world_demo")
target_link_libraries(ludus_gameplay_dialogue_replay PRIVATE
    Ludus::Behavior Ludus::FoundationParsingJson Ludus::GameplayCamera Ludus::GameplayWorld)
ludus_apply_app_policy(ludus_gameplay_dialogue_replay)
set_target_properties(ludus_gameplay_dialogue_replay PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_gameplay_dialogue_replay PRIVATE
    "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Werror>")

enable_testing()
add_test(NAME ludus_gameplay_dialogue_replay COMMAND ludus_gameplay_dialogue_replay)
set_tests_properties(ludus_gameplay_dialogue_replay PROPERTIES LABELS "gameplay;behavior" TIMEOUT 30)
