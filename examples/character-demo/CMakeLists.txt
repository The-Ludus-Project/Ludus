# One sample, two builds: a standalone project against an installed SDK, and a subdirectory of the engine that also
# runs its unit tests. Guide: docs/examples/character-demo.md.
cmake_minimum_required(VERSION 3.29)
option(LUDUS_CHARACTER_HEADLESS "Build only the simulation and its CPU qualification" OFF)
if(NOT TARGET Ludus::GraphicsRenderer)
    project(LudusCharacterDemo LANGUAGES CXX)
    set(character_components Animation ProceduralCharacter FoundationLogging FoundationThreading FoundationTime)
    if(NOT LUDUS_CHARACTER_HEADLESS)
        list(APPEND character_components GraphicsRenderer GameplayWorld Input Platform PlatformPacing FoundationFilesystem)
    endif()
    find_package(Ludus CONFIG REQUIRED COMPONENTS ${character_components})
    include(CTest)
endif()

# The SDK installs the character beside the sample; an engine checkout keeps it with the scene sources.
set(character_assets "${CMAKE_CURRENT_SOURCE_DIR}/assets/neutral-human")
if(NOT EXISTS "${character_assets}/rig.json")
    cmake_path(SET character_assets NORMALIZE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/scenes/characters/neutral-human")
endif()

function(character_demo_configure target)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(${target})
    else()
        ludus_apply_app_policy(${target})
        set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
        target_compile_options(${target} PRIVATE
            "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Werror>"
            "$<$<CXX_COMPILER_ID:MSVC>:/W4;/WX>")
    endif()
endfunction()

# Simulation: no renderer, RHI or window dependency.
add_library(character_demo_simulation STATIC
    src/character_assets.cpp src/animation_edit.cpp src/animation_file.cpp src/character_meshes.cpp src/character_motion.cpp)
target_include_directories(character_demo_simulation PUBLIC src)
target_link_libraries(character_demo_simulation
    PUBLIC Ludus::ProceduralCharacter Ludus::Animation Ludus::FoundationMath
    PRIVATE Ludus::FoundationLogging Ludus::FoundationParsingJson)
character_demo_configure(character_demo_simulation)

if(BUILD_TESTING)
    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
endif()

if(BUILD_TESTING OR LUDUS_CHARACTER_HEADLESS)
    add_executable(character_demo_qualification src/qualification.cpp src/pose_ranges.cpp src/palette_blocks.cpp)
    target_compile_definitions(character_demo_qualification PRIVATE "LUDUS_CHARACTER_ASSETS=\"${character_assets}\"")
    target_compile_options(character_demo_qualification PRIVATE
        $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    target_link_libraries(character_demo_qualification PRIVATE character_demo_simulation
        Ludus::FoundationLogging Ludus::FoundationThreading Ludus::FoundationTime Ludus::FoundationMemory)
    character_demo_configure(character_demo_qualification)
    add_test(NAME character_demo_qualification COMMAND character_demo_qualification)
    # Sanitizers instrument both the oracle and the candidate for every frame of the sweep.
    set_tests_properties(character_demo_qualification PROPERTIES LABELS "animation;qualification" TIMEOUT 600)
endif()

if(LUDUS_BUILD_TESTS AND COMMAND ludus_enable_test_exceptions)
    if(Python3_Interpreter_FOUND)
        add_test(NAME character_demo_profile_report COMMAND "${Python3_EXECUTABLE}" -O
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_profile_skinning.py")
        set_tests_properties(character_demo_profile_report PROPERTIES LABELS "unit;animation" TIMEOUT 30)
    endif()
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(character_demo_tests tests/character_motion_tests.cpp tests/animation_edit_tests.cpp tests/lod_deformation_tests.cpp
        tests/mesh_simplifier.cpp)
    target_compile_definitions(character_demo_tests PRIVATE "LUDUS_CHARACTER_ASSETS=\"${character_assets}\"")
    target_link_libraries(character_demo_tests PRIVATE character_demo_simulation Catch2::Catch2WithMain)
    ludus_apply_project_defaults(character_demo_tests)
    ludus_enable_test_exceptions(character_demo_tests)
    add_test(NAME character_demo_tests COMMAND character_demo_tests)
    set_tests_properties(character_demo_tests PROPERTIES LABELS "unit;animation" TIMEOUT 120)
endif()

if(LUDUS_CHARACTER_HEADLESS OR (COMMAND ludus_apply_project_defaults AND NOT LUDUS_SLANG_COMPILER))
    return()
endif()

add_library(character_demo_scene STATIC src/character_scene.cpp)
target_link_libraries(character_demo_scene
    PUBLIC character_demo_simulation Ludus::GraphicsRenderer
    PRIVATE Ludus::FoundationLogging Ludus::FoundationThreading Ludus::FoundationTime)
character_demo_configure(character_demo_scene)
ludus_compile_renderer_shaders(TARGET character_demo_scene SHADERS renderer_flat renderer_composite renderer_output
    renderer_shadow renderer_lit renderer_lit_shadow renderer_lit_skinned renderer_lit_skinned_shadow renderer_motion
    renderer_motion_skinned renderer_motion_computed renderer_compute_skinning)
ludus_compile_shader(TARGET character_demo_scene NAME motion_view
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/motion_view.lusl" VERTEX VertexMain FRAGMENT FragmentMain RASTER)

add_executable(character_demo src/main.cpp src/character_capture.cpp src/character_window.cpp src/skinning_profile.cpp)
target_compile_definitions(character_demo PRIVATE "LUDUS_CHARACTER_ASSETS=\"${character_assets}\"")
target_link_libraries(character_demo PRIVATE character_demo_scene Ludus::FoundationParsingJson Ludus::GameplayWorld Ludus::Input Ludus::Platform
    Ludus::PlatformPacing Ludus::FoundationFilesystem Ludus::FoundationLogging Ludus::FoundationThreading
    Ludus::FoundationTime)
character_demo_configure(character_demo)

if(BUILD_TESTING)
    # The scripted capture runs simulation, skinning, shadows, motion vectors and presentation without a window.
    set(character_capture "${CMAKE_CURRENT_BINARY_DIR}/capture")
    file(MAKE_DIRECTORY "${character_capture}")
    add_test(NAME character_demo_capture COMMAND character_demo --capture "${character_capture}")
    if(Python3_Interpreter_FOUND)
        add_test(NAME character_demo_skinning_profile COMMAND "${Python3_EXECUTABLE}" -O
            "${CMAKE_CURRENT_SOURCE_DIR}/profile_skinning.py" "$<TARGET_FILE:character_demo>")
    else()
        add_test(NAME character_demo_skinning_profile COMMAND character_demo --profile-skinning "${character_capture}")
    endif()
    set_tests_properties(character_demo_capture character_demo_skinning_profile PROPERTIES LABELS "renderer;gpu;animation" TIMEOUT 300
        SKIP_RETURN_CODE 77)
endif()
