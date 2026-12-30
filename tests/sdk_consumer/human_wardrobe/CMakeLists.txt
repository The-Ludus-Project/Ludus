cmake_minimum_required(VERSION 3.29)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(LudusWardrobeReplay LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    include(CTest)
    find_package(Ludus CONFIG REQUIRED COMPONENTS ProceduralCharacter FoundationLogging)
endif()

add_executable(ludus_human_wardrobe_replay replay.cpp)
target_link_libraries(ludus_human_wardrobe_replay PRIVATE Ludus::ProceduralCharacter Ludus::FoundationLogging)
if(COMMAND ludus_apply_project_defaults)
    ludus_apply_project_defaults(ludus_human_wardrobe_replay)
else()
    ludus_apply_app_policy(ludus_human_wardrobe_replay)
endif()
# The quick PR suite requires a self-contained test. Reopen in a fresh process.
add_test(NAME ludus_human_wardrobe COMMAND "${CMAKE_COMMAND}"
    "-DREPLAY=$<TARGET_FILE:ludus_human_wardrobe_replay>"
    "-DFAMILY=${CMAKE_CURRENT_SOURCE_DIR}/../../scenes/characters/neutral-human"
    "-DSAVE_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/replay.cmake")
set_tests_properties(ludus_human_wardrobe PROPERTIES LABELS "unit;content;procedural" TIMEOUT 60)
