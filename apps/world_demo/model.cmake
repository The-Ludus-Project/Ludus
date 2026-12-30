# Build the same CPU-only game model in Ludus and in the installed SDK replay.
function(ludus_add_world_demo_model)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    file(READ "${source}/levels/first-room.world.json" LUDUS_FIRST_ROOM)
    file(READ "${source}/levels/second-room.world.json" LUDUS_SECOND_ROOM)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${source}/levels/first-room.world.json" "${source}/levels/second-room.world.json")
    configure_file("${source}/levels.h.in" levels.h @ONLY)
    # The built-in actor atlas, embedded so every build of the sample draws it without a data path.
    file(READ "${source}/sprites/actor.luspr" LUDUS_ACTOR_ATLAS HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," LUDUS_ACTOR_ATLAS "${LUDUS_ACTOR_ATLAS}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}/sprites/actor.luspr")
    configure_file("${source}/actor_atlas_data.h.in" actor_atlas_data.h @ONLY)

    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(layout "${source}/checkpoints/layout.py")
    set(history "${source}/checkpoints/v1.json" "${source}/checkpoints/v2.json" "${source}/checkpoints/v3.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${layout}" ${history})
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${layout}" "${CMAKE_CURRENT_BINARY_DIR}/checkpoint_layout.h" ${history}
        COMMAND_ERROR_IS_FATAL ANY)

    add_library(ludus_world_level STATIC "${source}/level.cpp" "${source}/world_level.cpp")
    target_include_directories(ludus_world_level PUBLIC "${source}" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ludus_world_level
        PUBLIC Ludus::FoundationContainers Ludus::FoundationIdentity Ludus::ProceduralEnvironment
        PRIVATE Ludus::FoundationParsingJson Ludus::FoundationMath)

    add_library(ludus_world_demo_model STATIC
        "${source}/level_resources.cpp" "${source}/room_shot.cpp" "${source}/session_checkpoint.cpp"
        "${source}/world.cpp" "${source}/player_rig.cpp" "${source}/room_water.cpp" "${source}/room_scatter.cpp"
        "${source}/session_flow.cpp" "${source}/agent_scenario.cpp")
    target_include_directories(ludus_world_demo_model PUBLIC "${source}" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ludus_world_demo_model
        PUBLIC ludus_world_level Ludus::GameplayWorld Ludus::GameplayCamera Ludus::GameplaySequencer Ludus::FoundationTime
               Ludus::FoundationMath Ludus::ProceduralEnvironment Ludus::PhysicsFluid Ludus::Animation
               Ludus::Resources Ludus::FoundationMemory
        PRIVATE Ludus::FoundationProfiling)

    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_world_level)
        ludus_apply_project_defaults(ludus_world_demo_model)
    else()
        set(warning_options -Wall -Wextra -Wpedantic -Werror)
        foreach(target ludus_world_level ludus_world_demo_model)
            target_compile_options(${target} PRIVATE
                "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:${warning_options};-fno-exceptions>")
        endforeach()
    endif()
endfunction()

function(ludus_add_world_agent_replay)
    add_executable(ludus_world_agent_replay "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tests/agent_scenario_replay.cpp")
    target_link_libraries(ludus_world_agent_replay PRIVATE ludus_world_demo_model)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_world_agent_replay)
    endif()
    add_test(NAME ludus_world_agent_replay COMMAND ludus_world_agent_replay)
    set_tests_properties(ludus_world_agent_replay PROPERTIES LABELS "unit;world-demo;gameplay" TIMEOUT 30)
endfunction()

# Native gameplay G3 fixture, shared by source and installed SDK builds.
function(ludus_add_world_cell_replay)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    set(pack "${CMAKE_CURRENT_BINARY_DIR}/world-cells.lupak")
    add_custom_command(OUTPUT "${pack}"
        COMMAND "${Python3_EXECUTABLE}" "${source}/cells/cook.py" "${source}/levels" "${pack}"
        DEPENDS "${source}/cells/cook.py" "${source}/../../scripts/python/pack_builder.py"
            "${source}/levels/first-room.world.json" "${source}/levels/second-room.world.json"
        VERBATIM)
    add_executable(ludus_world_cell_replay "${source}/cells/residency.cpp" "${source}/tests/cell_replay.cpp" "${pack}")
    target_include_directories(ludus_world_cell_replay PRIVATE "${source}")
    target_link_libraries(ludus_world_cell_replay PRIVATE ludus_world_level Ludus::FoundationMemory Ludus::FoundationFilesystem)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_world_cell_replay)
    endif()
    add_test(NAME ludus_world_cell_replay COMMAND ludus_world_cell_replay "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(ludus_world_cell_replay PROPERTIES LABELS "unit;world-demo;gameplay" TIMEOUT 30)
endfunction()

function(ludus_add_world_checkpoint_replay)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_executable(ludus_world_checkpoint_replay "${source}/tests/checkpoint_replay.cpp")
    target_link_libraries(ludus_world_checkpoint_replay PRIVATE ludus_world_demo_model)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_world_checkpoint_replay)
    endif()
    add_test(NAME ludus_world_checkpoint_replay COMMAND ludus_world_checkpoint_replay "${source}/tests/checkpoints")
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME ludus_world_checkpoint_history COMMAND
        "${Python3_EXECUTABLE}" "${source}/tests/checkpoints/check_history.py")
    set_tests_properties(ludus_world_checkpoint_replay ludus_world_checkpoint_history PROPERTIES LABELS "unit;world-demo;gameplay" TIMEOUT 30)
endfunction()

option(LUDUS_BUILD_HITCH_FIXTURE "Build the opt-in native World CPU hitch profiling fixture" OFF)
function(ludus_add_world_hitch_replay)
    if(NOT LUDUS_BUILD_HITCH_FIXTURE OR EMSCRIPTEN)
        return()
    endif()
    add_executable(ludus_world_hitch_replay
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tests/hitch_replay.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tests/hitch_short_worker.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tests/hitch_summary.cpp")
    target_link_libraries(ludus_world_hitch_replay PRIVATE ludus_world_demo_model
        Ludus::FoundationProfiling Ludus::FoundationThreadingProfiling)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_world_hitch_replay)
    endif()
endfunction()

# Staged generation and the cooked, fresh-process navigation replay use the same World components.
function(ludus_add_building_world)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_library(ludus_building_world STATIC "${source}/building/building_world.cpp" "${source}/building/courtyard.cpp")
    target_include_directories(ludus_building_world PUBLIC "${source}")
    target_link_libraries(ludus_building_world PUBLIC Ludus::ProceduralArchitecture Ludus::ContentTerrain Ludus::GameplayWorld)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_building_world)
    else()
        ludus_apply_app_policy(ludus_building_world)
    endif()
endfunction()

function(ludus_add_building_replay)
    ludus_add_building_world()
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_executable(ludus_building_replay "${source}/tests/building_replay.cpp")
    target_link_libraries(ludus_building_replay PRIVATE ludus_building_world Ludus::Content)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_building_replay)
    else()
        ludus_apply_app_policy(ludus_building_replay)
    endif()
    # Saving locks the folder without waiting, so each replay has its own and can run beside the others.
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/building-replay")
    file(MAKE_DIRECTORY "${directory}")
    add_test(NAME ludus_building_cook COMMAND ludus_building_replay cook "${directory}")
    add_test(NAME ludus_building_play COMMAND ludus_building_replay play "${directory}")
    set_tests_properties(ludus_building_cook PROPERTIES FIXTURES_SETUP courtyard)
    set_tests_properties(ludus_building_play PROPERTIES FIXTURES_REQUIRED courtyard)
    set_tests_properties(ludus_building_cook ludus_building_play PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 30)
endfunction()

# Generation P3: shared rig, wardrobe outfits and chassis assembly used by Editor preview and SDK replay.
function(ludus_add_assembly_world)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_library(ludus_assembly_world STATIC "${source}/assembly/assembly_world.cpp" "${source}/assembly/collar_world.cpp")
    target_include_directories(ludus_assembly_world PUBLIC "${source}")
    target_link_libraries(ludus_assembly_world
        PUBLIC Ludus::ProceduralSpatial Ludus::ProceduralCharacter Ludus::ProceduralGarment Ludus::PhysicsGarment Ludus::Content)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_assembly_world)
    else()
        ludus_apply_app_policy(ludus_assembly_world)
    endif()
endfunction()

function(ludus_add_assembly_replay)
    ludus_add_assembly_world()
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_executable(ludus_collar_replay "${source}/tests/collar_replay.cpp" "${source}/tests/collar_sweeps.cpp")
    target_link_libraries(ludus_collar_replay PRIVATE ludus_assembly_world Ludus::FoundationTime)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_collar_replay)
    else()
        ludus_apply_app_policy(ludus_collar_replay)
    endif()
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/collar-replay")
    file(MAKE_DIRECTORY "${directory}")
    add_test(NAME ludus_collar_cook COMMAND ludus_collar_replay cook "${directory}")
    add_test(NAME ludus_collar_play COMMAND ludus_collar_replay play "${directory}")
    set_tests_properties(ludus_collar_cook PROPERTIES FIXTURES_SETUP collar_p4)
    set_tests_properties(ludus_collar_play PROPERTIES FIXTURES_REQUIRED collar_p4)
    set_tests_properties(ludus_collar_cook ludus_collar_play PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 30)
    add_executable(ludus_assembly_replay "${source}/tests/assembly_replay.cpp")
    target_link_libraries(ludus_assembly_replay PRIVATE ludus_assembly_world)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_assembly_replay)
    else()
        ludus_apply_app_policy(ludus_assembly_replay)
    endif()
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/assembly-replay")
    file(MAKE_DIRECTORY "${directory}")
    add_test(NAME ludus_assembly_cook COMMAND ludus_assembly_replay cook "${directory}")
    add_test(NAME ludus_assembly_play COMMAND ludus_assembly_replay play "${directory}")
    set_tests_properties(ludus_assembly_cook PROPERTIES FIXTURES_SETUP assembly_p3)
    set_tests_properties(ludus_assembly_play PROPERTIES FIXTURES_REQUIRED assembly_p3)
    set_tests_properties(ludus_assembly_cook ludus_assembly_play PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 30)
endfunction()

# A two-tile region planned from arriving terrain, its streamed World and the interrupted-cook replay.
function(ludus_add_region_world)
    if(TARGET ludus_region_world)
        return()
    endif()
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    # The game reads published tiles only; the authored crossing adds the planner.
    add_library(ludus_region_world STATIC "${source}/region/region_world.cpp")
    target_link_libraries(ludus_region_world PUBLIC Ludus::Content Ludus::RegionTiles Ludus::GameplayWorld)
    add_library(ludus_region_crossing STATIC "${source}/region/crossing.cpp")
    target_link_libraries(ludus_region_crossing
        PUBLIC ludus_region_world Ludus::ProceduralArchitecture Ludus::ContentTerrain)
    foreach(target ludus_region_world ludus_region_crossing)
        target_include_directories(${target} PUBLIC "${source}")
        if(COMMAND ludus_apply_project_defaults)
            ludus_apply_project_defaults(${target})
        else()
            ludus_apply_app_policy(${target})
        endif()
    endforeach()
endfunction()

function(ludus_add_region_replay)
    ludus_add_region_world()
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_executable(ludus_region_replay "${source}/tests/region_replay.cpp")
    target_link_libraries(ludus_region_replay PRIVATE ludus_region_crossing Ludus::Content Ludus::ProceduralStorage Ludus::FoundationLogging)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(ludus_region_replay)
    else()
        ludus_apply_app_policy(ludus_region_replay)
    endif()
    # Each step is a process of its own, so the last ones see only what the earlier ones wrote.
    # Saving a manifest locks its folder without waiting, so the replay must not share one with other tests.
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/region-replay")
    file(MAKE_DIRECTORY "${directory}/region-cache" "${directory}/region-tiles")
    set(previous "")
    foreach(step serial publish stop resume play)
        add_test(NAME ludus_region_${step} COMMAND ludus_region_replay ${step} "${directory}")
        set_tests_properties(ludus_region_${step} PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 30
            FIXTURES_SETUP region_${step} FIXTURES_REQUIRED "${previous}")
        list(APPEND previous region_${step})
    endforeach()
endfunction()
