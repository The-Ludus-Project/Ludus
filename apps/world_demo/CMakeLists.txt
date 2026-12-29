# Camera renderer adapter is portable and testable without the level parser/RHI.
add_library(ludus_world_camera_view STATIC camera_view.cpp)
target_include_directories(ludus_world_camera_view PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_world_camera_view PUBLIC Ludus::GameplayCamera)
target_compile_options(ludus_world_camera_view PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
ludus_apply_project_defaults(ludus_world_camera_view)
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_world_camera_view_tests tests/camera_view_tests.cpp)
    target_link_libraries(ludus_world_camera_view_tests PRIVATE ludus_world_camera_view Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_camera_view_tests)
    ludus_enable_test_exceptions(ludus_world_camera_view_tests)
    add_test(NAME ludus_world_camera_view_tests COMMAND ludus_world_camera_view_tests)
    set_tests_properties(ludus_world_camera_view_tests PROPERTIES LABELS "unit;camera;world-demo")
    if(NOT MSVC AND NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
        add_executable(ludus_camera_allocation_tests tests/camera_allocation_tests.cpp)
        target_link_libraries(ludus_camera_allocation_tests PRIVATE ludus_world_camera_view Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_camera_allocation_tests)
        ludus_enable_test_exceptions(ludus_camera_allocation_tests)
        add_test(NAME ludus_camera_allocation_tests COMMAND ludus_camera_allocation_tests)
        set_tests_properties(ludus_camera_allocation_tests PROPERTIES LABELS "unit;camera;alloc")
    endif()
endif()

include(model.cmake)
ludus_add_world_demo_model()
if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    ludus_add_building_replay()
    ludus_add_assembly_replay()
    ludus_add_region_replay()
elseif(LUDUS_BUILD_EDITOR AND LUDUS_EDITOR_WORLD_DEMO)
    ludus_add_building_world()
    ludus_add_assembly_world()
    ludus_add_region_world()
endif()
ludus_add_world_hitch_replay()
# World-demo presentation and the RenderFrame adapter shared with the Editor's World viewport.
add_library(ludus_world_render_items STATIC actor_sprites.cpp render_items.cpp spawn_dust.cpp)
target_include_directories(ludus_world_render_items PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(ludus_world_render_items PUBLIC ludus_world_demo_model ludus_world_camera_view Ludus::GraphicsRenderer Ludus::GraphicsSprites Ludus::SpriteAtlas Ludus::FoundationContainers Ludus::FoundationMath
    PRIVATE Ludus::FoundationProfiling)
ludus_apply_project_defaults(ludus_world_render_items)
# Native --pacing-report measurements; observations use the RHI clock and submission identity.
add_library(ludus_world_demo_pacing STATIC frame_pacing.cpp)
target_include_directories(ludus_world_demo_pacing PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_world_demo_pacing PUBLIC Ludus::GraphicsRhi Ludus::PlatformPacing Ludus::FoundationContainers Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_world_demo_pacing)
if(LUDUS_BUILD_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME ludus_world_shader_layout COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/shader_layout_tests.py")
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_world_demo_tests tests/simulation_tests.cpp tests/water_tests.cpp)
    target_link_libraries(ludus_world_demo_tests PRIVATE ludus_world_demo_model Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_demo_tests)
    ludus_enable_test_exceptions(ludus_world_demo_tests)
    add_test(NAME ludus_world_demo_tests COMMAND ludus_world_demo_tests)
    set_tests_properties(ludus_world_demo_tests PROPERTIES LABELS "unit;world-demo")
    # Gameplay G1: addressed commands, cancellation scopes and the session flow state machine.
    add_executable(ludus_world_session_flow_tests tests/session_flow_tests.cpp)
    target_link_libraries(ludus_world_session_flow_tests PRIVATE ludus_world_demo_model Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_session_flow_tests)
    ludus_enable_test_exceptions(ludus_world_session_flow_tests)
    add_test(NAME ludus_world_session_flow_tests COMMAND ludus_world_session_flow_tests)
    set_tests_properties(ludus_world_session_flow_tests PROPERTIES LABELS "unit;world-demo;gameplay")
    if(NOT EMSCRIPTEN)
        add_executable(ludus_building_tests tests/building_tests.cpp)
        target_link_libraries(ludus_building_tests PRIVATE ludus_building_world Ludus::GraphicsTerrain Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_building_tests)
        ludus_enable_test_exceptions(ludus_building_tests)
        add_test(NAME ludus_building_tests COMMAND ludus_building_tests)
        set_tests_properties(ludus_building_tests PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 30)
        add_executable(ludus_assembly_tests tests/assembly_tests.cpp tests/collar_tests.cpp)
        target_link_libraries(ludus_assembly_tests PRIVATE ludus_assembly_world Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_assembly_tests)
        ludus_enable_test_exceptions(ludus_assembly_tests)
        add_test(NAME ludus_assembly_tests COMMAND ludus_assembly_tests)
        set_tests_properties(ludus_assembly_tests PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 30)
        add_executable(ludus_region_tests tests/region_tests.cpp tests/region_report.cpp)
        target_link_libraries(ludus_region_tests PRIVATE ludus_region_crossing Ludus::FoundationTime Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_region_tests)
        ludus_enable_test_exceptions(ludus_region_tests)
        add_test(NAME ludus_region_tests COMMAND ludus_region_tests)
        set_tests_properties(ludus_region_tests PROPERTIES LABELS "unit;world-demo;procedural" TIMEOUT 60)
        ludus_add_world_agent_replay()
        ludus_add_world_cell_replay()
        ludus_add_world_checkpoint_replay()
    endif()
    # Replays the committed identity migration manifest against the committed version-1 levels.
    file(READ levels/identity-migration.json LUDUS_IDENTITY_MIGRATION)
    file(READ authoring/world.schema.json LUDUS_WORLD_SCHEMA)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS levels/identity-migration.json authoring/world.schema.json)
    configure_file(tests/identity_fixtures.h.in tests/identity_fixtures.h @ONLY)
    add_executable(ludus_world_identity_tests tests/identity_tests.cpp)
    target_include_directories(ludus_world_identity_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/tests")
    target_link_libraries(ludus_world_identity_tests PRIVATE ludus_world_demo_model Ludus::ContentIdentity Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_identity_tests)
    ludus_enable_test_exceptions(ludus_world_identity_tests)
    add_test(NAME ludus_world_identity_tests COMMAND ludus_world_identity_tests)
    set_tests_properties(ludus_world_identity_tests PROPERTIES LABELS "unit;world-demo;identity")
    # Milestone 1 scatter integration: presentation/content isolation, catalog/manifest rejection and the digest.
    add_executable(ludus_world_scatter_tests tests/scatter_tests.cpp)
    target_link_libraries(ludus_world_scatter_tests PRIVATE ludus_world_demo_model Ludus::ProceduralEnvironment Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_scatter_tests)
    ludus_enable_test_exceptions(ludus_world_scatter_tests)
    add_test(NAME ludus_world_scatter_tests COMMAND ludus_world_scatter_tests)
    set_tests_properties(ludus_world_scatter_tests PROPERTIES LABELS "unit;world-demo;procedural")
    # Milestone 1 pull request 3: harvest tombstones, regrow ordinals, exhaustion and replay-hash tracking.
    add_executable(ludus_world_harvest_tests tests/harvest_tests.cpp)
    target_link_libraries(ludus_world_harvest_tests PRIVATE ludus_world_demo_model Ludus::ProceduralEnvironment Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_harvest_tests)
    ludus_enable_test_exceptions(ludus_world_harvest_tests)
    add_test(NAME ludus_world_harvest_tests COMMAND ludus_world_harvest_tests)
    set_tests_properties(ludus_world_harvest_tests PROPERTIES LABELS "unit;world-demo;procedural")
    add_executable(ludus_world_render_items_tests tests/actor_sprites_tests.cpp tests/render_items_tests.cpp tests/spawn_dust_tests.cpp)
    target_link_libraries(ludus_world_render_items_tests PRIVATE ludus_world_render_items Catch2::Catch2WithMain)
    target_compile_definitions(ludus_world_render_items_tests PRIVATE
        LUDUS_WORLD_SPRITE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/sprites")
    ludus_apply_project_defaults(ludus_world_render_items_tests)
    ludus_enable_test_exceptions(ludus_world_render_items_tests)
    add_test(NAME ludus_world_render_items_tests COMMAND ludus_world_render_items_tests)
    set_tests_properties(ludus_world_render_items_tests PROPERTIES LABELS "unit;world-demo;renderer")
    add_executable(ludus_world_demo_pacing_tests tests/frame_pacing_tests.cpp)
    target_include_directories(ludus_world_demo_pacing_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(ludus_world_demo_pacing_tests PRIVATE ludus_world_demo_pacing ludus_world_demo_model Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_demo_pacing_tests)
    ludus_enable_test_exceptions(ludus_world_demo_pacing_tests)
    add_test(NAME ludus_world_demo_pacing_tests COMMAND ludus_world_demo_pacing_tests)
    set_tests_properties(ludus_world_demo_pacing_tests PROPERTIES LABELS "unit;world-demo;time")
    if(NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN AND UNIX)
        add_executable(ludus_world_demo_allocation_tests tests/allocation_tests.cpp)
        target_link_libraries(ludus_world_demo_allocation_tests PRIVATE ludus_world_demo_model Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_world_demo_allocation_tests)
        ludus_enable_test_exceptions(ludus_world_demo_allocation_tests)
        add_test(NAME ludus_world_demo_allocation_tests COMMAND ludus_world_demo_allocation_tests)
        set_tests_properties(ludus_world_demo_allocation_tests PROPERTIES LABELS "unit;world-demo;alloc")
    endif()
endif()

# Native presentation consumers stay separate from World and the editor model.
if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$" AND (LUDUS_BUILD_WORLD_DEMO OR LUDUS_BUILD_TESTS))
    add_library(ludus_world_gameplay_audio STATIC gameplay_audio.cpp)
    target_link_libraries(ludus_world_gameplay_audio PUBLIC ludus_world_demo_model Ludus::AudioContent
        PRIVATE Ludus::FoundationLogging Ludus::FoundationMath Ludus::FoundationThreading Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_world_gameplay_audio)
    add_library(ludus_world_room_cues STATIC room_query.cpp room_cues.cpp room_companion.cpp)
    target_link_libraries(ludus_world_room_cues PUBLIC ludus_world_demo_model Ludus::Audio
        Ludus::FoundationFilesystem Ludus::Input PRIVATE Ludus::FoundationLogging)
    ludus_apply_project_defaults(ludus_world_room_cues)
    if(LUDUS_BUILD_TESTS)
        add_executable(ludus_world_gameplay_audio_tests tests/gameplay_audio_tests.cpp)
        target_link_libraries(ludus_world_gameplay_audio_tests PRIVATE ludus_world_gameplay_audio Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_world_gameplay_audio_tests)
        ludus_enable_test_exceptions(ludus_world_gameplay_audio_tests)
        add_test(NAME ludus_world_gameplay_audio_tests COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/gameplay_audio.py" "$<TARGET_FILE:ludus_world_gameplay_audio_tests>")
        set_tests_properties(ludus_world_gameplay_audio_tests PROPERTIES LABELS "unit;world-demo;audio" TIMEOUT 60)
        add_executable(ludus_world_room_cue_tests tests/room_cue_tests.cpp)
        target_link_libraries(ludus_world_room_cue_tests PRIVATE ludus_world_room_cues Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_world_room_cue_tests)
        ludus_enable_test_exceptions(ludus_world_room_cue_tests)
        add_test(NAME ludus_world_room_cue_tests COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/packed_cues.py" "$<TARGET_FILE:ludus_world_room_cue_tests>"
            "${PROJECT_SOURCE_DIR}/scripts/pack" "${CMAKE_CURRENT_SOURCE_DIR}/room-cues")
        set_tests_properties(ludus_world_room_cue_tests PROPERTIES LABELS "unit;world-demo;audio" TIMEOUT 60)
    endif()
endif()

if(LUDUS_BUILD_WORLD_DEMO)
    # The player's Renderer setup and per-frame view replacement on one explicit device.
    # Its renderer shaders need the shader tools this option already requires.
    add_library(ludus_world_frame_renderer STATIC frame_renderer.cpp)
    target_include_directories(ludus_world_frame_renderer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(ludus_world_frame_renderer PUBLIC ludus_world_render_items Ludus::GraphicsRenderer Ludus::GraphicsRhi)
    ludus_apply_project_defaults(ludus_world_frame_renderer)
    ludus_compile_renderer_shaders(TARGET ludus_world_frame_renderer SHADERS
        renderer_flat renderer_composite renderer_output renderer_overlay renderer_shadow)
    if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
        # Draws a real extraction on a headless device and reads the pixels back.
        add_executable(ludus_world_frame_renderer_tests tests/frame_renderer_tests.cpp tests/sprite_frame_tests.cpp)
        target_link_libraries(ludus_world_frame_renderer_tests PRIVATE ludus_world_frame_renderer Ludus::SpriteAtlasWriter Ludus::FoundationTime Catch2::Catch2WithMain)
        target_compile_definitions(ludus_world_frame_renderer_tests PRIVATE
            LUDUS_WORLD_SPRITE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/sprites")
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # This app is also built by installed SDK consumers. Resolve the source-tree
            # RHI target at generation because the engine declares it after World Demo.
            target_compile_definitions(ludus_world_frame_renderer_tests PRIVATE
                "$<$<TARGET_EXISTS:ludus_graphics_rhi>:LUDUS_WORLD_TEST_SURFACE_READBACK=1>")
            target_include_directories(ludus_world_frame_renderer_tests PRIVATE
                "$<$<TARGET_EXISTS:ludus_graphics_rhi>:${CMAKE_CURRENT_SOURCE_DIR}/../../modules/graphics/rhi/src>")
        endif()
        if(WIN32)
            ludus_attach_d3d12_agility(ludus_world_frame_renderer_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
                "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
        endif()
        ludus_apply_project_defaults(ludus_world_frame_renderer_tests)
        ludus_enable_test_exceptions(ludus_world_frame_renderer_tests)
        add_test(NAME ludus_world_frame_renderer_pixels COMMAND ludus_world_frame_renderer_tests)
        set_tests_properties(ludus_world_frame_renderer_pixels PROPERTIES LABELS "world-demo;renderer;gpu" TIMEOUT 60)
    endif()
    # Compile the actual frame loop once for the player and the native reload journey.
    add_library(ludus_world_application STATIC application.cpp)
    ludus_apply_project_defaults(ludus_world_application)
    add_executable(ludus_world_demo main.cpp)
    target_link_libraries(ludus_world_demo PRIVATE ludus_world_application)
    if(TARGET ludus_world_room_cues)
        target_compile_definitions(ludus_world_application PUBLIC LUDUS_WORLD_NATIVE_AUDIO=1)
        target_link_libraries(ludus_world_application PUBLIC ludus_world_room_cues ludus_world_gameplay_audio)
        if(LUDUS_BUILD_TESTS)
            add_executable(ludus_world_audio_frame_tests tests/audio_frame_tests.cpp)
            target_link_libraries(ludus_world_audio_frame_tests PRIVATE ludus_world_application
                Ludus::FoundationThreading Catch2::Catch2WithMain)
            ludus_apply_project_defaults(ludus_world_audio_frame_tests)
            ludus_enable_test_exceptions(ludus_world_audio_frame_tests)
            add_test(NAME ludus_world_audio_frame COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/gameplay_audio.py" "$<TARGET_FILE:ludus_world_audio_frame_tests>")
            set_tests_properties(ludus_world_audio_frame PROPERTIES LABELS "world-demo;audio;gpu" TIMEOUT 60)
        endif()
    endif()
    target_link_libraries(ludus_world_application PUBLIC ludus_world_demo_model ludus_world_demo_pacing ludus_world_frame_renderer Ludus::FoundationFilesystem Ludus::FoundationMemory Ludus::Input Ludus::Platform Ludus::GraphicsRhi Ludus::FoundationLogging Ludus::FoundationProfiling)
    if(WIN32)
        ludus_attach_d3d12_agility(ludus_world_demo "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
    endif()
    ludus_apply_project_defaults(ludus_world_demo)

    # Only native worker builds provide the development option. The player never links the compiler.
    if(TARGET ludus-shader-worker AND NOT EMSCRIPTEN)
        find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
        set(profile spirv)
        if(APPLE)
            set(profile metal)
        elseif(WIN32)
            set(profile dxil)
        endif()
        set(graph "${CMAKE_CURRENT_BINARY_DIR}/live-graph")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS stage_live_graph.py
            "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph.py"
            "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_build.py")
        execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/stage_live_graph.py"
            "${graph}" "${profile}" COMMAND_ERROR_IS_FATAL ANY)
        ludus_compile_render_graph(TARGET ludus_world_frame_renderer NAME world_graph
            MANIFEST "${graph}/main.lushader.json")
        target_sources(ludus_world_frame_renderer PRIVATE live_graph.cpp)
        target_compile_definitions(ludus_world_frame_renderer PUBLIC LUDUS_WORLD_LIVE_GRAPH=1)
        target_link_libraries(ludus_world_frame_renderer PUBLIC Ludus::ShaderDevelopment Ludus::FoundationMemory PRIVATE Ludus::FoundationLogging)
        if(LUDUS_BUILD_TESTS)
            add_executable(ludus_world_live_graph_tests tests/live_graph_tests.cpp)
            target_link_libraries(ludus_world_live_graph_tests PRIVATE ludus_world_application
                Ludus::FoundationThreading Catch2::Catch2WithMain)
            target_include_directories(ludus_world_live_graph_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src")
            if(WIN32)
                ludus_attach_d3d12_agility(ludus_world_live_graph_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
                    "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
            endif()
            ludus_apply_project_defaults(ludus_world_live_graph_tests)
            ludus_enable_test_exceptions(ludus_world_live_graph_tests)
            add_test(NAME ludus_world_live_graph COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/live_graph.py" "$<TARGET_FILE:ludus_world_live_graph_tests>"
                "$<TARGET_FILE:ludus-shader-worker>" "${graph}"
                "${CMAKE_CURRENT_BINARY_DIR}/ludus-graphs/ludus_world_frame_renderer/world_graph/helper"
                "${LUDUS_SLANG_COMPILER}" "${LUDUS_SPIRV_VALIDATOR}" "${LUDUS_DXC_DIRECTORY}")
            set_tests_properties(ludus_world_live_graph PROPERTIES LABELS "world-demo;renderer;shader;gpu" TIMEOUT 120)
        endif()
    endif()
    if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
        add_test(NAME ludus_editor_saved_world_launch
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/apps/editor/tests/saved_world_launch.py"
                "$<TARGET_FILE:ludus_world_demo>" "${CMAKE_COMMAND}")
        set_tests_properties(ludus_editor_saved_world_launch PROPERTIES LABELS "editor;world-demo" TIMEOUT 180)
        set(packed_world_arguments "$<TARGET_FILE:ludus_world_demo>"
            "${PROJECT_SOURCE_DIR}/scripts/pack" "${CMAKE_CURRENT_SOURCE_DIR}/levels")
        add_test(NAME ludus_world_packed_room
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/packed_world.py"
                ${packed_world_arguments})
        set_tests_properties(ludus_world_packed_room PROPERTIES LABELS "world-demo;content" TIMEOUT 120)
        # Every rejection happens before a window or GPU device opens.
        add_test(NAME ludus_world_demo_argument_errors
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/argument_errors.py"
                "$<TARGET_FILE:ludus_world_demo>" "${CMAKE_CURRENT_SOURCE_DIR}/levels")
        set_tests_properties(ludus_world_demo_argument_errors PROPERTIES LABELS "world-demo" TIMEOUT 60)
        if(WIN32)
            add_test(NAME ludus_world_packed_room_d3d12
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/packed_world.py"
                    ${packed_world_arguments} --windowed)
            set_tests_properties(ludus_world_packed_room_d3d12 PROPERTIES
                LABELS "world-demo;renderer;windows" TIMEOUT 120 RUN_SERIAL TRUE)
        endif()
    endif()
    if(EMSCRIPTEN)
        # main's frame stays live beneath Application::Start, whose call chain uses most of the 256 KiB stack.
        # A headless Session on that frame overflowed it; catch large locals during compilation.
        set_source_files_properties(main.cpp PROPERTIES COMPILE_OPTIONS -Wframe-larger-than=16384)
        target_link_options(ludus_world_demo PRIVATE -fno-exceptions -g0 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 -sMAXIMUM_MEMORY=268435456 -sSTACK_SIZE=262144 -sASSERTIONS=1
            # Report an overflow at the offending call instead of a later allocator abort.
            -sSTACK_OVERFLOW_CHECK=2)
        set_target_properties(ludus_world_demo PROPERTIES OUTPUT_NAME index SUFFIX ".js")
        configure_file(shell.html index.html COPYONLY)
    endif()
endif()
