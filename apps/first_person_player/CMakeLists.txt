if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The World loop and the ambience zones. The Editor auditions zones through the same adapter as the player.
    add_library(ludus_player_ambience STATIC player_ambience.cpp ambience_zone_playback.cpp ambience_trace.cpp)
    target_include_directories(ludus_player_ambience PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(ludus_player_ambience PUBLIC "$<COMPILE_ONLY:Ludus::GameplayPlayableWorld>" Ludus::AudioContent Ludus::FoundationStrings
            Ludus::GameplayAmbience Ludus::ContentAmbience
        PRIVATE Ludus::FoundationLogging Ludus::FoundationMath Ludus::FoundationParsingJson Ludus::FoundationThreading
            Ludus::FoundationTime Ludus::SceneFormat)
    ludus_apply_project_defaults(ludus_player_ambience)
endif()

add_library(ludus_player_earth_sky STATIC player_earth_sky.cpp player_sky_clock.cpp)
target_include_directories(ludus_player_earth_sky PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_earth_sky PUBLIC Ludus::GameplayPlayableWorld
    "$<COMPILE_ONLY:Ludus::GraphicsRenderer>" "$<COMPILE_ONLY:Ludus::GameplayTraversal>")
ludus_apply_project_defaults(ludus_player_earth_sky)

add_library(ludus_player_fluid_surface STATIC player_fluid_surface.cpp)
target_include_directories(ludus_player_fluid_surface PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_fluid_surface PUBLIC Ludus::FoundationTime Ludus::GameplayWorld
    Ludus::FoundationMath "$<COMPILE_ONLY:Ludus::GraphicsRenderer>" Ludus::PhysicsFluid
    PRIVATE Ludus::GameplayPlayableWorld)
ludus_apply_project_defaults(ludus_player_fluid_surface)

# Present the mounted climate as a cloud layer when the World has one.
add_library(ludus_player_cloud_weather STATIC player_cloud_weather.cpp)
target_include_directories(ludus_player_cloud_weather PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_cloud_weather
    PUBLIC Ludus::GameplayPlayableWorld Ludus::GameplayWeather Ludus::FoundationMath "$<COMPILE_ONLY:Ludus::GraphicsRenderer>")
ludus_apply_project_defaults(ludus_player_cloud_weather)

# Collidable voxel grids: their edits publish the player's colliders, the boxes' colliders and the draw geometry together.
add_library(ludus_player_voxels STATIC player_voxels.cpp)
target_include_directories(ludus_player_voxels PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_voxels
    PUBLIC Ludus::GameplayPhysics Ludus::GameplayPlayableWorld Ludus::GameplayTraversal Ludus::ContentVoxel
        "$<COMPILE_ONLY:Ludus::GraphicsRenderer>"
    PRIVATE Ludus::FoundationTime Ludus::RenderGraphFormat Ludus::SceneFormat)
ludus_apply_project_defaults(ludus_player_voxels)

add_library(ludus_player_simulation STATIC player_simulation.cpp player_file.cpp player_ambience_listener.cpp)
target_link_libraries(ludus_player_simulation PUBLIC ludus_player_cloud_weather ludus_player_fluid_surface
    ludus_player_voxels Ludus::GameplayAmbience Ludus::GameplayWildlife PRIVATE Ludus::GameplayPlayableWorld Ludus::ContentAmbience Ludus::SceneFormat Ludus::FoundationFilesystem)
ludus_apply_project_defaults(ludus_player_simulation)

# Composes a standalone window's title from the current prompt and the player's key bindings.
add_library(ludus_player_prompt STATIC player_prompt.cpp)
target_include_directories(ludus_player_prompt PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_prompt PUBLIC Ludus::FoundationStrings "$<COMPILE_ONLY:Ludus::Platform>"
    PRIVATE Ludus::Input)
ludus_apply_project_defaults(ludus_player_prompt)

# Decides when a packaged World explains a failed start to its player, and in which words.
add_library(ludus_player_failure STATIC player_failure.cpp)
target_include_directories(ludus_player_failure PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_failure PUBLIC Ludus::FoundationStrings)
ludus_apply_project_defaults(ludus_player_failure)

# Walks a route through the player's controls and reports where it stops.
add_library(ludus_player_walk_trial STATIC walk_trial.cpp player_voxel_record.cpp)
target_include_directories(ludus_player_walk_trial PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_walk_trial
    PUBLIC Ludus::FoundationFilesystem Ludus::FoundationMath Ludus::Input Ludus::ContentVoxel ludus_player_voxels
    PRIVATE ludus_player_simulation Ludus::SceneFormat Ludus::FoundationParsingJson Ludus::GameplayCamera)
ludus_apply_project_defaults(ludus_player_walk_trial)

add_library(ludus_player_sequences STATIC player_sequence.cpp)
target_include_directories(ludus_player_sequences PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_sequences
    PUBLIC Ludus::GameplayPlayableWorld Ludus::GameplayTraversal "$<COMPILE_ONLY:Ludus::GraphicsRenderer>"
    PRIVATE Ludus::SequenceContent Ludus::FoundationLogging)
ludus_apply_project_defaults(ludus_player_sequences)

add_library(ludus_player_pickups STATIC player_pickup.cpp player_flashlight.cpp)
target_include_directories(ludus_player_pickups PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_pickups PUBLIC Ludus::GameplayPlayableWorld Ludus::GameplayTraversal Ludus::Input
    "$<COMPILE_ONLY:Ludus::GraphicsRenderer>" PRIVATE Ludus::FoundationLogging)
ludus_apply_project_defaults(ludus_player_pickups)

add_library(ludus_player_switches STATIC player_switch.cpp)
target_include_directories(ludus_player_switches PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_switches PUBLIC Ludus::GameplayPlayableWorld Ludus::GameplayTraversal Ludus::Input
    PRIVATE Ludus::FoundationLogging)
ludus_apply_project_defaults(ludus_player_switches)

# The player's reader for cooked LudusBoundGraphs tables: admits each World's graph choice before activation (WB5).
add_library(ludus_player_graph_bindings STATIC player_graph_bindings.cpp)
target_include_directories(ludus_player_graph_bindings PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_graph_bindings PUBLIC Ludus::FoundationParsingJson Ludus::FoundationFilesystem
    PRIVATE ludus_player_render_logic Ludus::Content Ludus::RenderGraphFormat Ludus::FoundationStrings)
ludus_apply_project_defaults(ludus_player_graph_bindings)

# Render scripts and C++ render callbacks of a World's bound graph (RS6). Luau needs the Behavior component.
add_library(ludus_player_render_logic STATIC player_render_logic_payload.cpp player_render_logic.cpp player_render_script.cpp)
target_include_directories(ludus_player_render_logic PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_player_render_logic PUBLIC Ludus::RenderCallbacks Ludus::FoundationContainers
    PRIVATE Ludus::FoundationHash Ludus::FoundationLogging)
if(LUDUS_BUILD_BEHAVIOR AND NOT CMAKE_CROSSCOMPILING)
    # Bytecode is admitted only from the compiler paired with this interpreter (modules/runtime/behavior).
    file(SHA256 "${PROJECT_SOURCE_DIR}/config/luau_toolchain.json" player_script_profile)
    target_link_libraries(ludus_player_render_logic PRIVATE Ludus::RenderScripts)
    target_compile_definitions(ludus_player_render_logic PRIVATE LUDUS_PLAYER_RENDER_SCRIPTS
        "LUDUS_PLAYER_SCRIPT_PROFILE=\"${player_script_profile}\"")
    target_compile_definitions(ludus_player_render_logic INTERFACE LUDUS_PLAYER_RENDER_SCRIPTS)
endif()
ludus_apply_project_defaults(ludus_player_render_logic)

# install-sdk compares this Play trace even when local unit tests are off.
add_executable(ludus_wildlife_player "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/wildlife_player.cpp")
target_compile_definitions(ludus_wildlife_player PRIVATE LUDUS_WILDLIFE_PLAY=1)
target_link_libraries(ludus_wildlife_player PRIVATE ludus_player_simulation Ludus::PhysicsCollision)
ludus_apply_project_defaults(ludus_wildlife_player)
if(NOT LUDUS_BUILD_TESTS)
    set_target_properties(ludus_wildlife_player PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)

    if(NOT CMAKE_CROSSCOMPILING)
        ludus_require_python("Player render logic fixture")
        set(render_logic_fixture "${CMAKE_CURRENT_BINARY_DIR}/render_logic")
        set(render_logic_arguments "")
        if(LUDUS_BUILD_BEHAVIOR)
            set(render_logic_arguments --script-tools "${PROJECT_BINARY_DIR}/modules/runtime/behavior")
        endif()
        set(render_logic_sources "${render_logic_fixture}/generated/registry.cpp")
        foreach(callback IN ITEMS counter tally unsteady)
            list(APPEND render_logic_sources "${render_logic_fixture}/native/project/${callback}.cpp")
        endforeach()
        file(GLOB render_logic_tooling CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_*.py")
        add_custom_command(OUTPUT ${render_logic_sources}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_logic_fixture.py"
                "${render_logic_fixture}" ${render_logic_arguments}
            DEPENDS tests/render_logic_fixture.py ${render_logic_tooling}
                "${PROJECT_SOURCE_DIR}/scripts/python/test_render_graph_logic_cook.py"
                "${PROJECT_SOURCE_DIR}/scripts/python/test_render_graph_binding_cook.py"
                "${PROJECT_SOURCE_DIR}/scripts/python/test_render_graph_bindings.py"
                "${PROJECT_SOURCE_DIR}/tests/fixtures/world_graph_bindings.json"
            VERBATIM)
        add_executable(ludus_player_render_logic_tests tests/player_render_logic_tests.cpp ${render_logic_sources})
        target_include_directories(ludus_player_render_logic_tests PRIVATE "${render_logic_fixture}/generated/include")
        target_compile_definitions(ludus_player_render_logic_tests
            PRIVATE "LUDUS_RENDER_LOGIC_FIXTURE=\"${render_logic_fixture}\"")
        target_link_libraries(ludus_player_render_logic_tests PRIVATE ludus_player_render_logic ludus_test_files
            Ludus::FoundationStrings Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_player_render_logic_tests)
        ludus_enable_test_exceptions(ludus_player_render_logic_tests)
        add_test(NAME ludus_player_render_logic_tests COMMAND ludus_player_render_logic_tests)
        set_tests_properties(ludus_player_render_logic_tests PROPERTIES LABELS "unit;world;render-graph" TIMEOUT 60)
    endif()

    add_executable(ludus_player_graph_binding_tests tests/player_graph_binding_tests.cpp)
    target_link_libraries(ludus_player_graph_binding_tests PRIVATE ludus_player_graph_bindings ludus_test_files
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_graph_binding_tests)
    ludus_enable_test_exceptions(ludus_player_graph_binding_tests)
    add_test(NAME ludus_player_graph_binding_tests COMMAND ludus_player_graph_binding_tests)
    set_tests_properties(ludus_player_graph_binding_tests PROPERTIES LABELS "unit;world" TIMEOUT 30)
    if(TARGET ludus_player_ambience)
        add_executable(ludus_player_ambience_tests tests/player_ambience_tests.cpp tests/ambience_zone_tests.cpp)
        target_include_directories(ludus_player_ambience_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/audio/tests"
            "${PROJECT_SOURCE_DIR}/modules/gameplay/ambience/tests")
        target_link_libraries(ludus_player_ambience_tests PRIVATE ludus_player_ambience ludus_test_files
            Ludus::FoundationThreading Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_player_ambience_tests)
        ludus_enable_test_exceptions(ludus_player_ambience_tests)
        add_test(NAME ludus_player_ambience_tests COMMAND ludus_player_ambience_tests "~[ambience-walk]")
        set_tests_properties(ludus_player_ambience_tests PROPERTIES LABELS "unit;world;audio" TIMEOUT 60)
        # Sleeps 1 ms on each of 3600 ticks for the decode worker. All cases together took 50 s on a macOS runner.
        add_test(NAME ludus_player_ambience_walk COMMAND ludus_player_ambience_tests "[ambience-walk]")
        set_tests_properties(ludus_player_ambience_walk PROPERTIES LABELS "unit;world;audio" TIMEOUT 120)
    endif()
    ludus_require_python("First-person response trace analysis")
    add_test(NAME ludus_first_person_response_analysis
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_input_response.py")
    set_tests_properties(ludus_first_person_response_analysis PROPERTIES LABELS "unit;world" TIMEOUT 30)

    add_executable(ludus_player_pickup_tests tests/player_pickup_tests.cpp)
    target_link_libraries(ludus_player_pickup_tests PRIVATE ludus_player_pickups ludus_player_switches Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_pickup_tests)
    ludus_enable_test_exceptions(ludus_player_pickup_tests)
    add_test(NAME ludus_player_pickup_tests COMMAND ludus_player_pickup_tests)
    set_tests_properties(ludus_player_pickup_tests PROPERTIES LABELS "unit;world" TIMEOUT 30)

    add_executable(ludus_player_switch_tests tests/player_switch_tests.cpp)
    target_link_libraries(ludus_player_switch_tests PRIVATE ludus_player_switches Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_switch_tests)
    ludus_enable_test_exceptions(ludus_player_switch_tests)
    add_test(NAME ludus_player_switch_tests COMMAND ludus_player_switch_tests)
    set_tests_properties(ludus_player_switch_tests PROPERTIES LABELS "unit;world" TIMEOUT 30)

    add_executable(ludus_player_earth_sky_tests tests/player_earth_sky_tests.cpp)
    target_link_libraries(ludus_player_earth_sky_tests PRIVATE ludus_player_earth_sky Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_earth_sky_tests)
    ludus_enable_test_exceptions(ludus_player_earth_sky_tests)
    add_test(NAME ludus_player_earth_sky_tests COMMAND ludus_player_earth_sky_tests)
    set_tests_properties(ludus_player_earth_sky_tests PROPERTIES LABELS "unit;world")

    add_executable(ludus_player_sequence_tests tests/player_sequence_tests.cpp)
    target_link_libraries(ludus_player_sequence_tests PRIVATE ludus_player_sequences Ludus::SequenceContent
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_sequence_tests)
    ludus_enable_test_exceptions(ludus_player_sequence_tests)
    add_test(NAME ludus_player_sequence_tests COMMAND ludus_player_sequence_tests)
    set_tests_properties(ludus_player_sequence_tests PROPERTIES LABELS "unit;world;sequence" TIMEOUT 30)

    add_executable(ludus_player_fluid_surface_tests tests/player_fluid_surface_tests.cpp)
    target_link_libraries(ludus_player_fluid_surface_tests PRIVATE ludus_player_simulation Ludus::GameplayPlayableWorld
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_fluid_surface_tests)
    ludus_enable_test_exceptions(ludus_player_fluid_surface_tests)
    add_test(NAME ludus_player_fluid_surface_tests COMMAND ludus_player_fluid_surface_tests)
    set_tests_properties(ludus_player_fluid_surface_tests PROPERTIES LABELS "unit;world;fluid" TIMEOUT 30)

    add_executable(ludus_player_voxels_tests tests/player_voxels_tests.cpp)
    target_include_directories(ludus_player_voxels_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer"
        "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(ludus_player_voxels_tests PRIVATE ludus_player_walk_trial ludus_player_simulation
        Ludus::Content Ludus::GameplayPlayableWorld Ludus::GraphicsRenderer Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_voxels_tests)
    ludus_enable_test_exceptions(ludus_player_voxels_tests)
    add_test(NAME ludus_player_voxels_tests COMMAND ludus_player_voxels_tests)
    set_tests_properties(ludus_player_voxels_tests PROPERTIES LABELS "unit;world;collision" TIMEOUT 60)

    add_executable(ludus_first_person_walking_tests tests/walking_controller_tests.cpp)
    target_include_directories(ludus_first_person_walking_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/traversal")
    target_link_libraries(ludus_first_person_walking_tests PRIVATE Ludus::GameplayTraversal Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_first_person_walking_tests)
    ludus_enable_test_exceptions(ludus_first_person_walking_tests)
    add_test(NAME ludus_first_person_walking_tests COMMAND ludus_first_person_walking_tests)
    set_tests_properties(ludus_first_person_walking_tests PROPERTIES LABELS "unit;collision")

    add_executable(ludus_player_walk_trial_tests tests/walk_trial_tests.cpp)
    target_link_libraries(ludus_player_walk_trial_tests PRIVATE ludus_player_walk_trial Ludus::GameplayTraversal
        Ludus::GameplayCamera Ludus::FoundationParsingJson ludus_test_files Catch2::Catch2WithMain Ludus::SceneFormat)
    ludus_apply_project_defaults(ludus_player_walk_trial_tests)
    ludus_enable_test_exceptions(ludus_player_walk_trial_tests)
    add_test(NAME ludus_player_walk_trial_tests COMMAND ludus_player_walk_trial_tests)
    set_tests_properties(ludus_player_walk_trial_tests PROPERTIES LABELS "unit;world" TIMEOUT 30)

    add_executable(ludus_first_person_view_tests tests/player_view_tests.cpp)
    target_link_libraries(ludus_first_person_view_tests PRIVATE Ludus::FoundationMath Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_first_person_view_tests)
    ludus_enable_test_exceptions(ludus_first_person_view_tests)
    add_test(NAME ludus_first_person_view_tests COMMAND ludus_first_person_view_tests)
    set_tests_properties(ludus_first_person_view_tests PROPERTIES LABELS "unit")

    add_executable(ludus_first_person_prompt_tests tests/player_prompt_tests.cpp)
    target_link_libraries(ludus_first_person_prompt_tests PRIVATE ludus_player_prompt Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_first_person_prompt_tests)
    ludus_enable_test_exceptions(ludus_first_person_prompt_tests)
    add_test(NAME ludus_first_person_prompt_tests COMMAND ludus_first_person_prompt_tests)
    set_tests_properties(ludus_first_person_prompt_tests PROPERTIES LABELS "unit" TIMEOUT 30)

    add_executable(ludus_first_person_failure_tests tests/player_failure_tests.cpp)
    target_link_libraries(ludus_first_person_failure_tests PRIVATE ludus_player_failure Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_first_person_failure_tests)
    ludus_enable_test_exceptions(ludus_first_person_failure_tests)
    add_test(NAME ludus_first_person_failure_tests COMMAND ludus_first_person_failure_tests)
    set_tests_properties(ludus_first_person_failure_tests PROPERTIES LABELS "unit" TIMEOUT 30)

    add_executable(ludus_first_person_device_tests tests/player_device_tests.cpp)
    target_include_directories(ludus_first_person_device_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(ludus_first_person_device_tests
        PRIVATE "$<COMPILE_ONLY:Ludus::GraphicsRenderer>" Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_first_person_device_tests)
    ludus_enable_test_exceptions(ludus_first_person_device_tests)
    add_test(NAME ludus_first_person_device_tests COMMAND ludus_first_person_device_tests)
    set_tests_properties(ludus_first_person_device_tests PROPERTIES LABELS "unit")

    add_executable(ludus_weather_player "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/weather_player.cpp")
    target_link_libraries(ludus_weather_player PRIVATE ludus_player_simulation ludus_weather_golden_corpus
        Ludus::GameplayPlayableWorld Ludus::FoundationParsingJson)
    ludus_apply_project_defaults(ludus_weather_player)
    add_test(NAME ludus_weather_play COMMAND ludus_weather_player)
    set_tests_properties(ludus_weather_play PROPERTIES LABELS "unit;weather" TIMEOUT 30)

    add_test(NAME ludus_wildlife_play COMMAND ludus_wildlife_player)
    set_tests_properties(ludus_wildlife_play PROPERTIES LABELS "unit;gameplay" TIMEOUT 30)

    # Seasonal climates of environment generation EG5 through the player's session, across region and season boundaries.
    add_executable(ludus_climate_player "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/climate_player.cpp")
    target_link_libraries(ludus_climate_player PRIVATE ludus_player_simulation Ludus::ProceduralClimate
        Ludus::GameplayPlayableWorld Ludus::FoundationParsingJson)
    ludus_apply_project_defaults(ludus_climate_player)
    add_test(NAME ludus_climate_play COMMAND ludus_climate_player)
    set_tests_properties(ludus_climate_play PROPERTIES LABELS "unit;weather" TIMEOUT 30)

    add_executable(ludus_player_cloud_weather_tests tests/player_cloud_weather_tests.cpp)
    target_link_libraries(ludus_player_cloud_weather_tests
        PRIVATE ludus_player_simulation Ludus::SceneFormat Ludus::ContentWeather Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_player_cloud_weather_tests)
    ludus_enable_test_exceptions(ludus_player_cloud_weather_tests)
    add_test(NAME ludus_player_cloud_weather_tests COMMAND ludus_player_cloud_weather_tests)
    set_tests_properties(ludus_player_cloud_weather_tests PROPERTIES LABELS "unit;weather" TIMEOUT 60)
endif()

# Share the native Play renderer with the optional World replay. Neither needs a second copy
# of the player shaders or the player UI to submit the same cooked graph.
option(LUDUS_VOXEL_GI_STUDY "Build the voxel GI replay in the native Editor tests" OFF)
if((APPLE AND NOT EMSCRIPTEN AND LUDUS_BUILD_SHADER_WORKER) OR
   (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_BUILD_EDITOR AND LUDUS_BUILD_TESTS AND LUDUS_EDITOR_RENDER_PREVIEW) OR
   LUDUS_VOXEL_GI_STUDY)
    add_library(ludus_player_renderer STATIC EXCLUDE_FROM_ALL player_renderer.cpp player_scene.cpp)
    target_link_libraries(ludus_player_renderer PUBLIC ludus_cooked_scene Ludus::GameplayTraversal
        Ludus::GameplayPlayableWorld Ludus::GraphicsRenderer PRIVATE Ludus::FoundationLogging
        Ludus::FoundationThreading Ludus::FoundationTime Ludus::SceneFormat)
    ludus_apply_project_defaults(ludus_player_renderer)
    ludus_compile_renderer_shaders(TARGET ludus_player_renderer SHADERS renderer_flat renderer_composite renderer_overlay)
    get_property(player_graph GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_DIR)
    ludus_compile_render_graph(TARGET ludus_player_renderer NAME player_raster
        MANIFEST "${player_graph}/main.lushader.json")
endif()

if(APPLE AND NOT EMSCRIPTEN AND LUDUS_BUILD_SHADER_WORKER)
    add_executable(ludus_first_person_player
        main.cpp raster_trial.cpp player_capture.cpp player_behavior.cpp player_world.cpp
        player_route.cpp player_prompt.mm player_failure.mm input_trial.cpp route_hitch.cpp player_sky_control.cpp player_graph_selection.cpp
        player_render_providers.cpp player_render_results.cpp player_render_text.cpp)
    target_sources(ludus_first_person_player PRIVATE player_capture.h player_failure.h player_prompt.h player_pickup.h player_route.h player_world.h
        route_hitch.h player_graph_selection.h player_render_providers.h player_render_results.h player_render_text.h)
    target_link_libraries(ludus_first_person_player PRIVATE Ludus::GameplayTraversal Ludus::GameplayPlayableWorld
        ludus_player_ambience ludus_player_pickups ludus_player_graph_bindings ludus_player_walk_trial ludus_player_render_logic
        ludus_player_simulation ludus_player_sequences ludus_player_switches ludus_player_earth_sky ludus_player_prompt ludus_player_failure
        ludus_cooked_scene Ludus::GraphicsRenderer Ludus::Platform Ludus::FoundationFilesystem Ludus::FoundationTime
        Ludus::FoundationLogging Ludus::FoundationProfiling Ludus::SceneFormat)
    ludus_apply_project_defaults(ludus_first_person_player)
    ludus_configure_cocoa_target(ludus_first_person_player)
    # RS6: C++ render callbacks of one project plan. The cooked logic names the plan, so another project, World set
    # or flavor is rejected before its World starts.
    set(LUDUS_PLAYER_CALLBACKS_PROJECT "" CACHE PATH "Project whose C++ render callbacks the first-person player runs")
    set(LUDUS_PLAYER_CALLBACKS_WORLD "" CACHE STRING "Project-relative World that selects those callbacks")
    set(LUDUS_PLAYER_CALLBACKS_GRAPH "" CACHE STRING "Graph key of those callbacks, empty for the World's default")
    set(LUDUS_PLAYER_CALLBACKS_CONFIGURATION "" CACHE STRING "Configuration of those callbacks, empty for the default")
    option(LUDUS_PLAYER_CALLBACKS_SHIPPING "Leave Development callbacks out of the first-person player" OFF)
    if(LUDUS_PLAYER_CALLBACKS_PROJECT)
        set(player_callbacks PROJECT "${LUDUS_PLAYER_CALLBACKS_PROJECT}" WORLD "${LUDUS_PLAYER_CALLBACKS_WORLD}")
        foreach(option IN ITEMS GRAPH CONFIGURATION)
            if(LUDUS_PLAYER_CALLBACKS_${option})
                list(APPEND player_callbacks ${option} "${LUDUS_PLAYER_CALLBACKS_${option}}")
            endif()
        endforeach()
        if(LUDUS_PLAYER_CALLBACKS_SHIPPING)
            list(APPEND player_callbacks SHIPPING)
        endif()
        include("${PROJECT_SOURCE_DIR}/cmake/LudusRenderCallbacks.cmake")
        ludus_add_render_callbacks(ludus_player_render_callbacks ${player_callbacks})
        target_link_libraries(ludus_first_person_player PRIVATE ludus_player_render_callbacks)
        target_compile_definitions(ludus_first_person_player PRIVATE LUDUS_PLAYER_RENDER_CALLBACKS)
    endif()
    if(LUDUS_BUILD_FLAVOR STREQUAL "Release")
        ludus_sdk_register_feature(PlayableWorldRaster)
        # WB5: the player admits a World's cooked bound graph table (world_release.BOUND_GRAPH_FEATURE).
        ludus_sdk_register_feature(PlayableWorldBoundGraphs)
        if(LUDUS_BUILD_BEHAVIOR)
            # RS6: the player runs cooked Luau render scripts (world_release.RENDER_LOGIC_FEATURE).
            ludus_sdk_register_feature(PlayableWorldRenderLogic)
        endif()
        # World Release copies the player into Ludus World.app/Contents/MacOS and the SDK runtime libraries it
        # names below into Contents/Frameworks (scripts/python/ludus_tools/world_release.py).
        set_target_properties(ludus_first_person_player PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
        install(TARGETS ludus_first_person_player
            RUNTIME DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/players" COMPONENT PlayableWorldRaster)
        set(player_frameworks "")
        if(LUDUS_ENABLE_OIDN)
            set(player_frameworks ${LUDUS_OIDN_RUNTIME_LIBRARIES})
        endif()
        list(TRANSFORM player_frameworks PREPEND "\"")
        list(TRANSFORM player_frameworks APPEND "\"")
        list(JOIN player_frameworks ", " player_frameworks)
        set(player_runtime "${CMAKE_CURRENT_BINARY_DIR}/ludus_first_person_player.runtime.json")
        file(WRITE "${player_runtime}" "{\"schemaVersion\": 1, \"frameworks\": [${player_frameworks}]}\n")
        install(FILES "${player_runtime}"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/players" COMPONENT PlayableWorldRaster)
    endif()

    if(LUDUS_BUILD_TESTS AND LUDUS_COMPILED_LOG_LEVEL LESS_EQUAL 2)
        ludus_require_python("Native World route fixture")
        target_sources(ludus_first_person_player PRIVATE tests/route_drawable.mm)
        target_include_directories(ludus_first_person_player PRIVATE "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src")
        target_compile_definitions(ludus_first_person_player PRIVATE LUDUS_ROUTE_DRAWABLE_TEST)
        target_link_libraries(ludus_first_person_player PRIVATE "-framework Metal" "-framework QuartzCore")
        add_test(NAME ludus_first_person_world_fade
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/route_fixture.py"
                "$<TARGET_FILE:ludus_first_person_player>" --fade)
        set_tests_properties(ludus_first_person_world_fade PROPERTIES TIMEOUT 240 LABELS "native;renderer;gpu")
        add_test(NAME ludus_first_person_world_route
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/route_fixture.py"
                "$<TARGET_FILE:ludus_first_person_player>")
        set_tests_properties(ludus_first_person_world_route PROPERTIES TIMEOUT 240 LABELS "native;renderer")
        add_test(NAME ludus_first_person_world_pickup
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/route_fixture.py"
                "$<TARGET_FILE:ludus_first_person_player>" --pickup)
        set_tests_properties(ludus_first_person_world_pickup PROPERTIES TIMEOUT 240 LABELS "native;renderer;gpu")
        add_test(NAME ludus_first_person_world_switch
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                --switch "$<TARGET_FILE:ludus_first_person_player>")
        set_tests_properties(ludus_first_person_world_switch PROPERTIES TIMEOUT 240 LABELS "native;renderer")
    endif()
    if(LUDUS_BUILD_BEHAVIOR)
        ludus_require_python("World Behavior cooking")
        set(world_behavior_directory "${CMAKE_CURRENT_BINARY_DIR}/world_behavior")
        set(world_behavior_cooker "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/behavior_cook.py")
        set(world_behavior_tools "${PROJECT_SOURCE_DIR}/out/luau-probe/host-compiler")
        # The light contract is the first World Interact contract. The door contract adds a counter and OpenDoor.
        set(world_behavior_light_source "${CMAKE_CURRENT_SOURCE_DIR}/behaviors")
        set(world_behavior_door_source "${CMAKE_CURRENT_SOURCE_DIR}/behaviors/door")
        foreach(world_behavior IN ITEMS light door)
            set(world_behavior_source "${world_behavior_${world_behavior}_source}")
            file(GLOB world_behavior_scripts CONFIGURE_DEPENDS "${world_behavior_source}/*.luau")
            add_custom_command(OUTPUT "${world_behavior_directory}/${world_behavior}/contract.h"
                COMMAND "${Python3_EXECUTABLE}" "${world_behavior_cooker}"
                    --contract "${world_behavior_source}/contract.json"
                    --package "${world_behavior_source}/package.json"
                    --output "${world_behavior_directory}/${world_behavior}"
                    --profile "${PROJECT_BINARY_DIR}/modules/runtime/behavior/profile.json"
                    --compiler "${world_behavior_tools}/luau-compile"
                    --analyzer "${world_behavior_tools}/luau-analyze"
                DEPENDS "${world_behavior_cooker}" "${PROJECT_BINARY_DIR}/modules/runtime/behavior/profile.json"
                    "${world_behavior_source}/contract.json" "${world_behavior_source}/package.json"
                    ${world_behavior_scripts}
                VERBATIM)
            target_sources(ludus_first_person_player PRIVATE "${world_behavior_directory}/${world_behavior}/contract.h")
        endforeach()
        target_include_directories(ludus_first_person_player PRIVATE "${world_behavior_directory}")
        target_compile_definitions(ludus_first_person_player PRIVATE LUDUS_FIRST_PERSON_BEHAVIOR)
        target_link_libraries(ludus_first_person_player PRIVATE Ludus::Behavior)
        if(LUDUS_BUILD_TESTS)
            add_test(NAME ludus_first_person_world_behavior
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                    "$<TARGET_FILE:ludus_first_person_player>" "${world_behavior_directory}/light")
            set_tests_properties(ludus_first_person_world_behavior PROPERTIES TIMEOUT 180 LABELS "native;renderer")
            add_test(NAME ludus_first_person_world_door
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                    --door "$<TARGET_FILE:ludus_first_person_player>" "${world_behavior_directory}/light"
                    "${world_behavior_directory}/door")
            set_tests_properties(ludus_first_person_world_door PROPERTIES TIMEOUT 180 LABELS "native;renderer")
            if(LUDUS_BUILD_EDITOR)
                if(LUDUS_COMPILED_LOG_LEVEL LESS_EQUAL 2)
                    set(flashlight_viewport_arguments)
                    if(LUDUS_EDITOR_RENDER_PREVIEW)
                        set(flashlight_viewport_arguments --viewport-tests "$<TARGET_FILE:ludus_editor_tests>")
                    endif()
                    add_test(NAME ludus_first_person_flashlight
                        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/flashlight_fixture.py"
                            "$<TARGET_FILE:ludus_editor>" "$<TARGET_FILE:ludus_first_person_player>"
                            "${world_behavior_directory}/light" ${flashlight_viewport_arguments})
                    set_tests_properties(ludus_first_person_flashlight PROPERTIES TIMEOUT 420
                        ENVIRONMENT "QT_QPA_PLATFORM=cocoa" LABELS "native;editor;renderer;gpu")
                endif()
                add_test(NAME ludus_first_person_editor_behavior
                    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                        "$<TARGET_FILE:ludus_first_person_player>" "${world_behavior_directory}/light"
                        "$<TARGET_FILE:ludus_editor>" "${PROJECT_SOURCE_DIR}/tests/fixtures/first_play/first-play.world.json")
                set_tests_properties(ludus_first_person_editor_behavior PROPERTIES TIMEOUT 180 LABELS "native;editor")
            endif()
        endif()
    endif()
    if(LUDUS_BUILD_TESTS)
        ludus_require_python("Native World flicker verification")
        add_test(NAME ludus_first_person_world_flicker
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                --flicker "$<TARGET_FILE:ludus_first_person_player>")
        set_tests_properties(ludus_first_person_world_flicker PROPERTIES TIMEOUT 180 LABELS "native;renderer")
        if(LUDUS_BUILD_EDITOR)
            add_test(NAME ludus_first_person_world_day_night
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                    --day-night "$<TARGET_FILE:ludus_first_person_player>" "$<TARGET_FILE:ludus_editor>"
                    "${PROJECT_SOURCE_DIR}/tests/fixtures/first_play/first-play.world.json")
            set_tests_properties(ludus_first_person_world_day_night PROPERTIES TIMEOUT 360 LABELS "native;renderer;editor")
        endif()
        # A packaged World that cannot start names the problem, and exits at once when nobody can click.
        add_test(NAME ludus_first_person_packaged_failure
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/packaged_failure_fixture.py"
                "$<TARGET_FILE:ludus_first_person_player>")
        set_tests_properties(ludus_first_person_packaged_failure PROPERTIES TIMEOUT 120 LABELS "native;macos")
        # G4 standalone fallback: one capture with Metal's capture layer, then exit.
        add_test(NAME ludus_first_person_standalone_capture
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_fixture.py"
                --standalone-capture "$<TARGET_FILE:ludus_first_person_player>")
        set_tests_properties(ludus_first_person_standalone_capture PROPERTIES TIMEOUT 300
            LABELS "native;renderer;graphics-capture")
    endif()
    target_link_libraries(ludus_first_person_player PRIVATE ludus_player_renderer)
    if(LUDUS_BUILD_TESTS AND LUDUS_COMPILED_LOG_LEVEL LESS_EQUAL 2 AND TARGET luslc)
        # WB5: two Worlds with distinct bound graphs, cooked for Metal with the same helpers and tools.
        add_test(NAME ludus_first_person_world_bound_graphs
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/bound_graph_fixture.py"
                "$<TARGET_FILE:ludus_first_person_player>" --default-graph "${player_graph}"
                --helper "${CMAKE_CURRENT_BINARY_DIR}/ludus-graphs/ludus_player_renderer/player_raster/helper"
                --compiler "${LUDUS_SLANG_COMPILER}" --luslc "$<TARGET_FILE:luslc>")
        set_tests_properties(ludus_first_person_world_bound_graphs PROPERTIES TIMEOUT 600
            LABELS "native;renderer;gpu;world-graph-bindings")
        if(LUDUS_BUILD_BEHAVIOR)
            # RS6: render scripts in two Worlds that share a graph, for development and shipping players. The hosted
            # route also needs the Editor tests; without them the relocated and packaged players are compared.
            set(player_hosted_tests "")
            if(LUDUS_BUILD_EDITOR)
                set(player_hosted_tests --hosted-tests "$<TARGET_FILE:ludus_editor_tests>")
            endif()
            add_test(NAME ludus_first_person_world_render_logic
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_logic_route_fixture.py"
                    "$<TARGET_FILE:ludus_first_person_player>" --default-graph "${player_graph}"
                    --helper "${CMAKE_CURRENT_BINARY_DIR}/ludus-graphs/ludus_player_renderer/player_raster/helper"
                    --compiler "${LUDUS_SLANG_COMPILER}" --luslc "$<TARGET_FILE:luslc>"
                    --script-tools "${PROJECT_BINARY_DIR}/modules/runtime/behavior" ${player_hosted_tests})
            set_tests_properties(ludus_first_person_world_render_logic PROPERTIES TIMEOUT 900
                LABELS "native;renderer;gpu;world-graph-bindings;render-scripts")
        endif()
    endif()
endif()

# Match the installed SDK replay with the same Play renderer and the same linear package.
if(TARGET ludus_player_renderer AND LUDUS_BUILD_TESTS)
    add_executable(ludus_fog_player_trial EXCLUDE_FROM_ALL
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/world_features/fog_play.cpp")
    target_include_directories(ludus_fog_player_trial PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(ludus_fog_player_trial PRIVATE ludus_player_renderer ludus_player_simulation Ludus::FoundationFilesystem
        Ludus::FoundationParsingJson Ludus::SceneFormat)
    ludus_apply_project_defaults(ludus_fog_player_trial)
endif()

# Replay an Editor-prepared terrain World through the native player renderer on Vulkan.
# Reuse the cliff trial driver and its graph readback. No Cocoa player UI on Linux.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_BUILD_EDITOR AND LUDUS_BUILD_TESTS AND LUDUS_EDITOR_RENDER_PREVIEW)
    add_executable(ludus_terrain_player_trial EXCLUDE_FROM_ALL
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/cliff_world/main.cpp"
        raster_trial.cpp)
    target_include_directories(ludus_terrain_player_trial PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(ludus_terrain_player_trial PRIVATE ludus_cooked_scene
        Ludus::GameplayTraversal Ludus::GameplayPlayableWorld Ludus::GraphicsRenderer Ludus::Platform
        Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationParsingJson
        Ludus::FoundationLogging Ludus::FoundationThreading Ludus::SceneFormat)
    ludus_apply_project_defaults(ludus_terrain_player_trial)
    target_link_libraries(ludus_terrain_player_trial PRIVATE ludus_player_renderer)
endif()
