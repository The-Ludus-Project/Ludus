# Optional Qt Widgets editor workspace (native E0 and browser preview).
#
# This file is only entered when LUDUS_BUILD_EDITOR=ON (see the top-level
# CMakeLists.txt). All Qt discovery is local to this directory so a default
# (Editor OFF) native/browser configure never searches for Qt (E01). Qt headers
# stay in private app headers and .cpp files; no Editor target or header is added
# to the installed Ludus SDK export set.

# --- Native-host gating ------------------------------------------------------
# Native hosts share Qt Widgets and use the platform process adapter.
if(NOT EMSCRIPTEN)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        # Linux reference host.
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|x86_64|amd64|AMD64)$")
        # Cocoa Qt plugin; Metal belongs to the separately launched game.
    elseif(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        # Win32 Qt plugin and Direct3D 12.
    else()
        message(FATAL_ERROR "The native Editor supports Windows x64, Linux x64 and macOS arm64/x64; browser builds require the pinned Qt WebAssembly toolchain.")
    endif()
endif()

# Maximum WebAssembly memory of the browser editor (QT_WASM_MAXIMUM_MEMORY below). The browser
# file budget derives from it (src/internal/browser_folder.h); native builds compile the same
# admission code for its tests.
set(ludus_editor_wasm_maximum_memory_bytes 2147483648)
add_compile_definitions(LUDUS_EDITOR_WASM_MAXIMUM_MEMORY_BYTES=${ludus_editor_wasm_maximum_memory_bytes}ULL)

# Initial WebAssembly memory of the browser editor (QT_WASM_INITIAL_MEMORY below). It must hold the
# static data and the 5 MiB stack, or the link fails. Keep EDITOR_INITIAL_MEMORY_PAGES in
# scripts/python/web_package.py equal to it.
set(ludus_editor_wasm_initial_memory_bytes 67108864)

if(EMSCRIPTEN)
    set(editor_process_sources src/browser_processes.cpp)
    set(editor_audio_source src/audio_preview_browser.cpp)
else()
    set(editor_process_sources src/tool_process.cpp src/play_process.cpp src/source_watch.cpp)
    # The startup sound needs a device that may start without a user gesture: native only.
    set(editor_audio_source src/audio_preview.cpp src/score_audition.cpp src/startup_sound_player.cpp)
endif()

# --- Qt discovery (local to the enabled editor only) -------------------------
# Use APIs available in Qt 6.4; require at least 6.4. Core/Gui/Widgets/Network, as
# native system libraries or the pinned source-built WebAssembly Qt.
# Qt is installed only by opted-in editor setup;
# it is never added to the engine Conan recipe or SDK.
if(EMSCRIPTEN)
    find_package(Qt6 6.4 QUIET COMPONENTS Core Gui Widgets Network)
else()
    find_package(Qt6 6.4 QUIET COMPONENTS Core Gui Widgets Network Concurrent OPTIONAL_COMPONENTS Positioning)
endif()
if(NOT Qt6_FOUND)
    ludus_dependency_error("Editor workspace" "Qt 6.4+ Core, Gui, Widgets, Network and native Concurrent"
        "Qt development packages are missing or incompatible. Qt6_DIR='${Qt6_DIR}'."
        "For native Linux setup, run ./init.sh --cli --with-editor from the repository root. For browser setup, follow docs/development/browser-editor.md. For an existing Qt installation set Qt6_DIR; or disable the editor with -DLUDUS_BUILD_EDITOR=OFF.")
endif()

if(NOT EMSCRIPTEN)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tools/ui-scroll-trials" "${PROJECT_BINARY_DIR}/tools/ui-scroll-trials" EXCLUDE_FROM_ALL)
endif()

# QT_NO_KEYWORDS forbids the unprefixed signals/slots/emit macros so Qt's macro
# vocabulary cannot collide with engine/standard identifiers; use Q_SIGNALS/
# Q_SLOTS/Q_EMIT and the typed (pointer-to-member) connect overloads instead.
# AUTOMOC is enabled per target below, not globally.

# --- Build-service policy limits ----------------------------------------------
# Keep UI bounds and document admission tied to the owning build-service policy.
# Read after Qt discovery so a missing Qt still reports its setup diagnostic.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(scene_query_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_ray.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${scene_query_policy}")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c
        "import json,sys; sys.path.insert(0, sys.argv[1]); from ludus_tools.render_graph_ray import SCENE_QUERY_LIMITS; print(json.dumps(SCENE_QUERY_LIMITS))"
        "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE scene_query_status OUTPUT_VARIABLE scene_query_limits ERROR_VARIABLE scene_query_error)
if(NOT scene_query_status EQUAL 0)
    message(FATAL_ERROR "Cannot read scene query limits: ${scene_query_error}")
endif()
set(scene_query_definitions)
foreach(limit MIN_SURFACE_QUERIES MAX_SURFACE_QUERIES MIN_VISIBILITY_QUERIES MAX_VISIBILITY_QUERIES)
    string(JSON scene_query_limit GET "${scene_query_limits}" "${limit}")
    list(APPEND scene_query_definitions "LUDUS_EDITOR_${limit}=${scene_query_limit}")
endforeach()
set_source_files_properties(src/render_graph_scene_authoring.cpp
    PROPERTIES COMPILE_DEFINITIONS "${scene_query_definitions}")

# Import the compiler's admitted workgroup shapes into the shared canvas/Properties form.
set(scene_compute_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_ray.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${scene_compute_policy}")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c
        "import sys; sys.path.insert(0, sys.argv[1]); import json; from ludus_tools.render_graph_ray import SUPPORTED_WORKGROUP_SIZES; print(json.dumps(SUPPORTED_WORKGROUP_SIZES,separators=(',',':')))"
        "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE scene_compute_status OUTPUT_VARIABLE scene_compute_group_width ERROR_VARIABLE scene_compute_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT scene_compute_status EQUAL 0)
    message(FATAL_ERROR "Cannot read the scene compute group size: ${scene_compute_error}")
endif()
set_source_files_properties(src/render_graph_pipeline_node.cpp
    PROPERTIES COMPILE_DEFINITIONS "LUDUS_EDITOR_SCENE_COMPUTE_GROUPS=R\"policy(${scene_compute_group_width})policy\"")

# The settings form mirrors the build service's admission policy, not a second copy.
set(graph_settings_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_settings.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${graph_settings_policy}")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c
        "import json,sys; sys.path.insert(0, sys.argv[1]); from ludus_tools import render_graph_settings as policy; print(json.dumps({key:getattr(policy,key) for key in ('MAX_SETTINGS','MAX_NUMERIC_VALUE','MAX_SETTING_LABEL_LENGTH')}))"
        "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE graph_settings_status OUTPUT_VARIABLE graph_settings_limits ERROR_VARIABLE graph_settings_error)
if(NOT graph_settings_status EQUAL 0)
    message(FATAL_ERROR "Cannot read graph settings limits: ${graph_settings_error}")
endif()
set(graph_settings_definitions)
foreach(limit MAX_SETTINGS MAX_NUMERIC_VALUE MAX_SETTING_LABEL_LENGTH)
    string(JSON graph_settings_limit GET "${graph_settings_limits}" "${limit}")
    list(APPEND graph_settings_definitions "LUDUS_EDITOR_${limit}=${graph_settings_limit}")
endforeach()
set_source_files_properties(src/render_graph_settings_editor.cpp src/render_graph_configuration_template.cpp
    tests/render_graph_template_tests.cpp
    PROPERTIES COMPILE_DEFINITIONS "${graph_settings_definitions}")

# Shader authoring shares the build service's target-artifact and pipeline ceilings
# (render_graph_build_limits.h). Both counts follow from the manifest; no authored budget bounds them.
set(shader_build_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_build.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shader_build_policy}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import sys; sys.path.insert(0,sys.argv[1]); from ludus_tools.render_graph_build import LIMITS, RESERVED; print(LIMITS['artifacts'], LIMITS['pipelines'], ','.join(sorted(RESERVED)))"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE shader_build_status OUTPUT_VARIABLE shader_build_limits ERROR_VARIABLE shader_build_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT shader_build_status EQUAL 0)
    message(FATAL_ERROR "Cannot read shader build limits: ${shader_build_error}")
endif()
separate_arguments(shader_build_limits)
list(GET shader_build_limits 0 shader_artifact_limit)
list(GET shader_build_limits 1 shader_pipeline_limit)
list(GET shader_build_limits 2 shader_reserved_words)
set_source_files_properties(src/render_graph_shader_entries.cpp PROPERTIES
    COMPILE_DEFINITIONS "LUDUS_EDITOR_SHADER_RESERVED=\"${shader_reserved_words}\"")
set_property(SOURCE src/render_graph_shader_creation.cpp src/render_graph_configuration_template.cpp
    src/render_graph_techniques.cpp tests/render_graph_template_tests.cpp tests/render_graph_pipeline_tests.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS
    "LUDUS_EDITOR_MAX_SHADER_ARTIFACTS=${shader_artifact_limit}" "LUDUS_EDITOR_MAX_SHADER_PIPELINES=${shader_pipeline_limit}")

# Native snapshot transport uses the backend owner's encoded admission policy.
set(shader_context_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/shader_context.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shader_context_policy}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import sys; sys.path.insert(0,sys.argv[1]); from ludus_tools.shader_context import MAX_DRAFT_INPUT_BYTES; print(MAX_DRAFT_INPUT_BYTES)"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE shader_context_status OUTPUT_VARIABLE shader_context_input_limit ERROR_VARIABLE shader_context_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT shader_context_status EQUAL 0)
    message(FATAL_ERROR "Cannot read shader context wire limit: ${shader_context_error}")
endif()
set_source_files_properties(src/render_graph_shader_assistance.cpp src/renderer_workspace_provider_library.cpp PROPERTIES
    COMPILE_DEFINITIONS "LUDUS_EDITOR_SHADER_CONTEXT_INPUT_BYTES=${shader_context_input_limit}")

# Finite option admission has one owner shared with installed host tooling.
set(graph_options_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_options.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${graph_options_policy}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import json,sys; sys.path.insert(0,sys.argv[1]); from ludus_tools import render_graph_options as policy; print(json.dumps({key:getattr(policy,key) for key in ('MAX_OPTIONS','MAX_VALUES','MAX_COMBINATIONS','MAX_LABEL_LENGTH','MAX_ENUM_LENGTH','MAX_NUMERIC_VALUE')}))"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE graph_options_status OUTPUT_VARIABLE graph_options_limits ERROR_VARIABLE graph_options_error)
if(NOT graph_options_status EQUAL 0)
    message(FATAL_ERROR "Cannot read option limits: ${graph_options_error}")
endif()
set(graph_options_definitions)
foreach(limit MAX_OPTIONS MAX_VALUES MAX_COMBINATIONS MAX_LABEL_LENGTH MAX_ENUM_LENGTH MAX_NUMERIC_VALUE)
    string(JSON graph_options_limit GET "${graph_options_limits}" "${limit}")
    list(APPEND graph_options_definitions "LUDUS_EDITOR_OPTIONS_${limit}=${graph_options_limit}")
endforeach()
set_source_files_properties(src/render_graph_options.cpp src/render_graph_provider_binding.cpp PROPERTIES
    COMPILE_DEFINITIONS "${graph_options_definitions}")

# The offline layout schema owns admission limits used by the Qt editor as well.
set(graph_layout_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_layout.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${graph_layout_policy}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import json,sys; sys.path.insert(0,sys.argv[1]); from ludus_tools import render_graph_layout as policy; print(json.dumps({key:value for key,value in vars(policy).items() if key.isupper()}))"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE graph_layout_status OUTPUT_VARIABLE graph_layout_limits ERROR_VARIABLE graph_layout_error)
if(NOT graph_layout_status EQUAL 0)
    message(FATAL_ERROR "Cannot read canvas layout limits: ${graph_layout_error}")
endif()
foreach(limit MAX_WIRE_ROUTES MAX_WIRE_REROUTE_POINTS MAX_COORDINATE MAX_COMMENT_FRAMES MAX_COMMENT_TITLE_CODEPOINTS MAX_COMMENT_NOTES_CODEPOINTS MIN_COMMENT_WIDTH MIN_COMMENT_HEIGHT)
    string(JSON ${limit} GET "${graph_layout_limits}" "${limit}")
endforeach()
set(graph_layout_directory "${CMAKE_CURRENT_BINARY_DIR}/comment-policy")
configure_file(src/internal/render_graph_layout_policy.h.in
    "${graph_layout_directory}/render_graph_layout_policy.h" @ONLY)
include_directories("${graph_layout_directory}")

# The CLI validator and package builder own the package source limits; the editor document holds
# exactly what they admit, so a package the CLI can build always opens and accepts templates.
set(graph_package_policies
    "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph.py"
    "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_build.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${graph_package_policies})
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import json,sys; sys.path.insert(0,sys.argv[1]); from ludus_tools import render_graph as graph, render_graph_build as build; print(json.dumps({'MAX_ASSETS': graph.MAX_ASSETS, 'MAX_ASSET_BYTES': graph.MAX_ASSET_BYTES, 'MAX_TOTAL_BYTES': graph.MAX_TOTAL_BYTES, 'MAX_FILES': build.MAX_FILES, 'MAX_FILE': build.MAX_FILE, 'MAX_BYTES': build.MAX_BYTES}))"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE graph_package_status OUTPUT_VARIABLE graph_package_limits ERROR_VARIABLE graph_package_error)
if(NOT graph_package_status EQUAL 0)
    message(FATAL_ERROR "Cannot read render-graph package limits: ${graph_package_error}")
endif()
foreach(limit MAX_ASSETS MAX_ASSET_BYTES MAX_TOTAL_BYTES MAX_FILES MAX_FILE MAX_BYTES)
    string(JSON ${limit} GET "${graph_package_limits}" "${limit}")
endforeach()
configure_file(src/internal/render_graph_package_policy.h.in
    "${graph_layout_directory}/render_graph_package_policy.h" @ONLY)

# One colour and spacing token file shared with the init window and the browser editor.
include(DesignTokens.cmake)

set(editor_viewport_sources
    src/internal/render_graph_extraction.h
    src/render_graph_extraction.cpp
    src/internal/viewport_device_description.h
    src/viewport_device_description.cpp
    src/internal/empty_world_view.h
    src/empty_world_view.cpp
    src/internal/viewport_size.h
    src/viewport_size.cpp
    src/internal/viewport_screenshot.h
    src/viewport_screenshot.cpp
    src/internal/ray_path_overlay.h
    src/ray_path_overlay.cpp
    src/internal/rt1_ray_path_overlay.h
    src/rt1_ray_path_overlay.cpp
    src/internal/camera_composition_evidence.h
    src/camera_composition_evidence.cpp
    src/internal/camera_composition_preview.h
    src/camera_composition_preview.cpp
    src/preview_viewport.cpp
    src/internal/viewport_debug_text.h
    src/viewport_debug_text.cpp
    src/internal/viewport_pass_bars.h
    src/viewport_pass_bars.cpp
    src/internal/viewport_hud_text.h
    src/internal/viewport_overlay_layout.h
    src/viewport_hud_text.cpp
    src/viewport_overlay_layout.cpp
    src/internal/viewport_object_overlay.h
    src/internal/mesh_silhouette.h
    src/mesh_silhouette.cpp
    src/internal/view_unprojection.h
    src/view_unprojection.cpp
    src/internal/viewport_object_interaction.h
    src/viewport_object_interaction.cpp
    src/terrain_probe_overlay.cpp
    src/internal/viewport_analytic_surface.h
    src/viewport_analytic_surface.cpp
    src/internal/viewport_gizmo_readout.h
    src/viewport_gizmo_readout.cpp
    src/internal/viewport_overlay_layer.h
    src/viewport_overlay_layer.cpp
    src/viewport_navigation.cpp
    src/viewport_walk_collision.cpp
    src/internal/play_spawn_footing.h
    src/play_spawn_footing.cpp
    src/internal/orientation_widget.h
    src/orientation_widget.cpp
    src/viewport_play_input.cpp
    src/internal/texture_inspection.h
    src/texture_inspection.cpp)
if(APPLE)
    list(APPEND editor_viewport_sources src/internal/viewport_relative_mouse.h src/viewport_relative_mouse_macos.mm)
endif()
if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    if(WIN32)
        find_package(Qt6 6.6 REQUIRED COMPONENTS Quick)
    else()
        find_package(Qt6 6.4 REQUIRED COMPONENTS Quick)
    endif()
    list(APPEND editor_viewport_sources src/internal/viewport_object_overlay_item.h
        src/viewport_object_overlay_item.cpp src/viewport_object_overlay_geometry.cpp)
    # RG3b trusted render-graph preview reads exported color back through the same frame reader.
    list(APPEND editor_viewport_sources src/internal/render_graph_preview.h src/render_graph_preview.cpp
         src/internal/render_graph_world_members.h src/render_graph_world_members.cpp
         src/internal/render_graph_result_reader.h src/render_graph_result_reader.cpp
         src/internal/world_data_render_feed.h src/world_data_render_feed.cpp
         src/internal/graph_buffer_reader.h src/graph_buffer_reader.cpp
        src/internal/graph_preview_size.h src/graph_preview_size.cpp
        src/internal/render_graph_device_profile.h src/render_graph_device_profile.cpp
        src/internal/viewport_raster_capture.h src/viewport_raster_capture.cpp
        src/internal/viewport_graph_capture.h src/viewport_graph_capture.cpp
        src/internal/reference_comparison_pass.h src/reference_comparison_pass.cpp
        src/internal/rendering_experiment.h src/rendering_experiment.cpp
        src/internal/rendering_experiment_run.h src/rendering_experiment_run.cpp
        src/internal/reconstruction_comparison.h src/reconstruction_comparison.cpp
        src/internal/reconstruction_comparison_run.h src/reconstruction_comparison_run.cpp
        src/internal/reconstruction_comparison_view.h src/reconstruction_comparison_view.cpp
        src/internal/graph_comparison_run.h src/graph_comparison_run.cpp
        src/internal/graph_comparison_panel.h src/graph_comparison_panel.cpp
        src/internal/saved_graph_comparison_view.h src/saved_graph_comparison_view.cpp
        src/internal/render_graph_capture_profile.h src/render_graph_capture_profile.cpp
        src/internal/render_graph_library_capture.h src/render_graph_library_capture.cpp
        src/internal/world_graph_view.h src/world_graph_view.cpp
        src/internal/viewport_graph_binding.h src/viewport_graph_binding.cpp
        src/internal/rendering_workspace_status.h src/rendering_workspace_status.cpp
        src/internal/viewport_render_recovery.h src/viewport_render_recovery.cpp
        src/internal/render_graph_worker.h src/render_graph_worker.cpp)
    # Ray path inspection: the diagnostic capture run, its workflow, the inspector panel and its dock.
    list(APPEND editor_viewport_sources
        src/internal/ray_path_capture.h src/ray_path_capture.cpp
        src/internal/ray_path_inspection.h src/ray_path_inspection.cpp
        src/internal/ray_path_inspector.h src/ray_path_inspector.cpp
        src/main_window_ray_paths.cpp)
    # The Renderer tab's texture viewer reads any graph attachment (colour or depth) back the same way.
    list(APPEND editor_viewport_sources
        src/internal/render_graph_targets.h src/render_graph_targets.cpp
        src/internal/graph_pixel_reader.h src/graph_pixel_reader.cpp
        src/internal/cpu_graph_run.h src/cpu_graph_run.cpp
        src/internal/cpu_graph_session.h src/cpu_graph_session.cpp
        src/internal/viewport_debug_panel.h src/viewport_debug_panel.cpp
        src/internal/graph_execution_panel.h src/graph_execution_panel.cpp
        src/internal/texture_viewer.h src/texture_viewer.cpp)
    # Play in the viewport: the game's hosted window and its imported frames as a frame source.
    list(APPEND editor_viewport_sources src/internal/play_viewport_source.h src/play_viewport_source.cpp)
    if(APPLE)
        list(APPEND editor_viewport_sources src/qt_viewport_device_metal.mm)
    elseif(WIN32)
        list(APPEND editor_viewport_sources src/qt_viewport_device_d3d12.cpp)
    else()
        list(APPEND editor_viewport_sources src/qt_viewport_device_vulkan.cpp)
    endif()
endif()

# Live viewport shaders rebuild the built-in renderer recipes from this checkout through the
# headless ludus-shader-worker (no Slang library enters the editor). The generated header names
# the recipe roots owned by LudusRendererShaders.cmake, the worker this build produced (empty
# without LUDUS_BUILD_SHADER_WORKER) and the pinned SPIR-V validator.
function(ludus_editor_enable_shader_reload target)
    ludus_get_renderer_shader_roots(recipe_directory include_directories)
    set(includes "")
    foreach(directory IN LISTS include_directories)
        string(APPEND includes "R\"ludus(${directory})ludus\", ")
    endforeach()
    set(worker "")
    if(TARGET ludus-shader-worker)
        set(worker "$<TARGET_FILE:ludus-shader-worker>")
        add_dependencies(${target} ludus-shader-worker)
    endif()
    set(validator "")
    if(NOT APPLE AND NOT WIN32 AND LUDUS_SPIRV_VALIDATOR)
        set(validator "${LUDUS_SPIRV_VALIDATOR}")
    endif()
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/shader-reload/${target}/$<CONFIG>")
    file(GENERATE OUTPUT "${directory}/ludus_editor_shader_reload_paths.h" CONTENT
"#pragma once
// Generated by apps/editor/CMakeLists.txt; paths of this build's renderer shader sources and tools.
namespace ludus::editor::shader_reload_paths
{
inline constexpr const char* RECIPE_DIRECTORY = R\"ludus(${recipe_directory})ludus\";
inline constexpr const char* INCLUDE_DIRECTORIES[] = {${includes}};
inline constexpr const char* WORKER_EXECUTABLE = R\"ludus(${worker})ludus\";
inline constexpr const char* SPIRV_VALIDATOR = R\"ludus(${validator})ludus\";
}
")
    # Public: the reload tests read the same paths and shader build interface as the objects they link.
    target_include_directories(${target} PUBLIC "${directory}")
    target_link_libraries(${target} PUBLIC Ludus::ShaderCompilerClient)
endfunction()
if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    list(APPEND editor_viewport_sources
        src/internal/preview_shader_build.h src/preview_shader_build.cpp
        src/internal/preview_shader_reload.h src/preview_shader_reload.cpp)
endif()

# Native RT1 traversal additionally needs the fixed query kernel and pinned SPIR-V Cross translator.
function(ludus_editor_enable_reference_queries target)
    ludus_compile_renderer_shaders(TARGET ${target} SHADERS renderer_reference renderer_reference_strand renderer_reference_reduce)
    target_compile_definitions(${target} PUBLIC LUDUS_EDITOR_REFERENCE_COMPUTE=1)
    if(NOT WIN32 AND LUDUS_SPIRV_CROSS)
        ludus_compile_ray_queries(TARGET ${target} NAME ray_query)
        # Public: the reference capture tests check the same capability as the objects they link.
        target_compile_definitions(${target} PUBLIC LUDUS_EDITOR_REFERENCE_NATIVE_QUERIES=1)
    endif()
endfunction()

# RG3b: the editor host compiles the checked-in RendererStatic offscreen fixture.
# Its generated header supplies the CPU interface identity every previewed runtime
# generation must match, and the same frozen fixture (header and .lurgrt) is the
# preview/live parity input of the editor tests. Profiles follow the host device.
function(ludus_editor_compile_render_graph_host target)
    set(input "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/offscreen")
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/render-graph-host/${target}")
    set(RG2_TEST_PROFILES "[\"spirv\", \"wgsl\"]")
    if(APPLE)
        set(RG2_TEST_PROFILES "[\"metal\", \"wgsl\"]")
    elseif(WIN32)
        set(RG2_TEST_PROFILES "[\"dxil\"]")
    endif()
    ludus_stage_render_graph_fixture("${input}" "${staged}")
    ludus_compile_render_graph(TARGET ${target} NAME editor_renderer_static
        MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
    set(editor_renderer_static_RUNTIME_PACKAGE "${editor_renderer_static_RUNTIME_PACKAGE}" PARENT_SCOPE)
    # The engine-owned default graph the Renderer tab shows when a project has none. Its
    # prebuilt generation previews with no project files or tools; its header's interface
    # identity is checked against the host fixture at compile time.
    get_property(default_graph GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_DIR)
    ludus_compile_render_graph(TARGET ${target} NAME editor_default_graph
        MANIFEST "${default_graph}/main.lushader.json" RUNTIME_PACKAGE)
    target_compile_definitions(${target} PRIVATE
        "LUDUS_EDITOR_DEFAULT_RENDER_GRAPH_RUNTIME=\"${editor_default_graph_RUNTIME_PACKAGE}\"")
endfunction()

function(ludus_editor_add_shader_api target)
    # Display the same callback declarations the graph compiler includes.
    qt_add_resources(${target} ludus_shader_api
        PREFIX "/shader-api" BASE "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders"
        FILES "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/ray_shader.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_shader.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/stochastic_reuse.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/primary_hit_record.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_query.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_analytic.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_field.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/emitter_chord.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_edge_hit.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_edge_visibility.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_detector.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/spectral_sensor.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/wave_field.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/wave_utd_edge.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/wave_sampling.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/wave_polarization.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_payload.slang"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_triangle_queries.luslh"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/triangle_loop_queries.luslh"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/compute_bvh_queries.luslh"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/spatial_antialiasing.luslh"
              "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/visibility_buffer.slang")
    qt_add_resources(${target} ludus_resampling_shader_api
        PREFIX "/shader-api" BASE "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        FILES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/stochastic_pairwise_mis.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/multiple_importance.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/prepared_categorical.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/complex.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/double_float.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/orthonormal_basis.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/aperture.slang"
              "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/ray_triangle.slang")
    # The headers LUSL programs include from the SDK (PROVIDED_HEADERS in render_graph_language.py), for
    # language assistance where no SDK is installed: the browser Editor.
    set(shader_directory "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders")
    qt_add_resources(${target} ludus_lusl_sdk
        PREFIX "/lusl-sdk" BASE "${shader_directory}"
        FILES "${shader_directory}/ray_shader.luslh" "${shader_directory}/scene_shader.luslh"
              "${shader_directory}/scene_payload.luslh" "${shader_directory}/scene_triangle_queries.luslh"
              "${shader_directory}/triangle_loop_queries.luslh" "${shader_directory}/compute_bvh_queries.luslh"
              "${shader_directory}/spatial_antialiasing.luslh")
    qt_add_resources(${target} ludus_lusl_sdk_math
        PREFIX "/lusl-sdk" BASE "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        FILES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/foundation_math.luslh")
endfunction()

# Lucide icon files (ISC, see icons/LICENSE) parsed by src/editor_icons.cpp.
function(ludus_editor_add_icons target)
    file(GLOB editor_icon_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/icons/*.svg")
    qt_add_resources(${target} ludus_editor_icons
        PREFIX "/icons" BASE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/icons" FILES ${editor_icon_files})
endfunction()

# Default World schema, mesh assets and extraction bindings.
function(ludus_editor_add_builtin_world target)
    qt_add_resources(${target} ludus_builtin_world
        PREFIX "/world" BASE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world"
        FILES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/world.schema.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/flashlight.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/terrain.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/aperture.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/analytic_surface.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/voxel.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/generated_human.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/distance_field.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/virtual_detector.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/absorbing_medium.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/atmosphere.component.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/render.preview.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/cube.mesh.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/plane.mesh.json"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/world/sphere.mesh.json")
    # Climate profiles of Ludus::ProceduralClimate, offered by World > Environment > Generate.
    set(profile_directory "${PROJECT_SOURCE_DIR}/modules/content/procedural/climate/profiles")
    qt_add_resources(${target} ludus_climate_profiles
        PREFIX "/climate-profiles" BASE "${profile_directory}"
        FILES "${profile_directory}/temperate_maritime.climateprofile.json"
              "${profile_directory}/cold_continental.climateprofile.json"
              "${profile_directory}/hot_desert.climateprofile.json")
    if(NOT EMSCRIPTEN)
        qt_add_resources(${target} ludus_terrain_geography
            PREFIX "/terrain" BASE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/terrain"
            FILES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/terrain/copernicus.py")
    endif()
    # Public-domain tzdb zone.tab: the time zone of a chosen Earth location (world_earth_time_zone.cpp).
    qt_add_resources(${target} ludus_earth_time_zones
        PREFIX "/time-zones" BASE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/time_zones"
        FILES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/time_zones/zone.tab")
endfunction()

# The default graph's authored sources, read-only inside the editor (also in builds
# without the native preview), so the Renderer tab can show and copy them.
function(ludus_editor_add_default_render_graph target)
    set(restir_template "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/restir_di")
    file(GLOB restir_template_shaders CONFIGURE_DEPENDS
        "${restir_template}/main_shaders/*.slang" "${restir_template}/main_shaders/*.lusl"
        "${restir_template}/main_shaders/*.luslh")
    qt_add_resources(${target} ludus_restir_configuration
        PREFIX "/render-graph/templates/restir-di" BASE "${restir_template}"
        FILES "${restir_template}/library.lurender.json" "${restir_template}/main.lushader.json.in"
              ${restir_template_shaders})
    foreach(template_directory IN ITEMS visibility_buffer visibility_secondary_rays tiled_vbuffer_nee compute_ray_tracing
            simple_compute_ray_tracing mixed_geometry virtual_detector veach_guibas_mis line_sampling ris_projected_solid_angle salesin_jarosz_lines
            polygonal_light_sampling slice_sampling_luminaire rough_pair_slice steinberg_plt steinberg_physical_optics wave_tracing restir_gi rao_blackwell_mh guided_restir_fg_plus conditional_restir one_more_vertex_nee light_transformer)
        string(REPLACE "_" "-" template_identity "${template_directory}")
        set(visibility_template "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/${template_directory}")
        file(GLOB template_sources CONFIGURE_DEPENDS
            "${visibility_template}/main_shaders/*.slang" "${visibility_template}/main_shaders/*.lusl"
            "${visibility_template}/main_shaders/*.luslh")
        if(template_directory STREQUAL "visibility_buffer")
            list(APPEND template_sources "${visibility_template}/resolve_library.lurender.json"
                "${visibility_template}/resolve.lushader.json.in"
                "${visibility_template}/starter_library.lurender.json" "${visibility_template}/starter.lushader.json.in")
        endif()
        if(template_directory STREQUAL "light_transformer")
            list(APPEND template_sources "${visibility_template}/light_transformer/model.json")
        endif()
        qt_add_resources(${target} "ludus_${template_directory}_configuration"
            PREFIX "/render-graph/templates/${template_identity}" BASE "${visibility_template}"
            FILES "${visibility_template}/library.lurender.json" "${visibility_template}/main.lushader.json.in"
                  ${template_sources})
    endforeach()
    # One catalog lists the built-in graphs, snippets and node types every template picker offers.
    qt_add_resources(${target} ludus_render_graph_templates
        PREFIX "/render-graph" BASE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources"
        FILES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/resources/render_graph_templates.json")
    get_property(default_graph GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_DIR)
    get_property(default_graph_files GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_FILES)
    list(TRANSFORM default_graph_files PREPEND "${default_graph}/")
    qt_add_resources(${target} ludus_default_render_graph
        PREFIX "/render-graph/default" BASE "${default_graph}" FILES ${default_graph_files})
endfunction()

# Interpreter-driven fixtures use the configured host Python.
set_source_files_properties(tests/external_code_editor_tests.cpp tests/render_graph_execution_plan_tests.cpp PROPERTIES
    COMPILE_DEFINITIONS "LUDUS_EDITOR_TEST_PYTHON=\"${Python3_EXECUTABLE}\"")
# Source provenance admission follows the offline compiler's existing expanded-node/pass bounds.
set(graph_plan_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${graph_plan_policy}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import json,sys; sys.path.insert(0,sys.argv[1]); from ludus_tools import render_graph as p; print(json.dumps({k:getattr(p,k) for k in ('PLAN_VERSION','MAX_NODES','MAX_EXPANDED_NODES','MAX_PASSES','MAX_DEPTH','MAX_CONFIGURATIONS')}))"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE graph_plan_status OUTPUT_VARIABLE graph_plan_limits ERROR_VARIABLE graph_plan_error)
if(NOT graph_plan_status EQUAL 0)
    message(FATAL_ERROR "Cannot read execution plan limits: ${graph_plan_error}")
endif()
foreach(limit PLAN_VERSION MAX_NODES MAX_EXPANDED_NODES MAX_PASSES MAX_DEPTH MAX_CONFIGURATIONS)
    string(JSON PLAN_${limit} GET "${graph_plan_limits}" "${limit}")
endforeach()
configure_file(src/internal/render_graph_plan_policy.h.in
    "${graph_layout_directory}/render_graph_plan_policy.h" @ONLY)

# One atomic publication boundary shared by editor source and graph saves.
add_library(ludus_editor_file_write STATIC src/editor_file_write.cpp)
target_include_directories(ludus_editor_file_write PRIVATE src)
target_compile_definitions(ludus_editor_file_write PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_file_write PRIVATE Qt6::Core
    "$<$<PLATFORM_ID:Windows>:Ludus::FoundationFilesystem>")
ludus_apply_project_defaults(ludus_editor_file_write)

# --- Shared editor logic library ---------------------------------------------
# The transition function, project store, tool-process protocol framing and log
# buffer live in a library so offscreen tests can exercise them without creating
# widgets or launching tools. All headers are private (src/internal).
include(cmake/EditorCrashReporting.cmake)
ludus_add_crash_diagnostics()

add_library(ludus_editor_core STATIC
    src/browser_player.cpp
    src/internal/browser_viewport_backend.h
    src/browser_viewport_backend.cpp
    src/internal/tool_process.h
    src/internal/play_process.h
    src/internal/source_watch.h
    src/workspace.cpp
    src/internal/setup_guidance.h
    src/setup_guidance.cpp
    src/project_store.cpp
    src/recent_projects.cpp
    src/tool_operation.cpp
    src/internal/engine_pin.h
    src/engine_pin.cpp
    ${editor_process_sources}
    src/log_buffer.cpp
    src/internal/timing_view.h
    src/timing_view.cpp
)
set_target_properties(ludus_editor_core PROPERTIES AUTOMOC ON)
target_include_directories(ludus_editor_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ludus_editor_core PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_core
    PUBLIC
        Qt6::Core
    PRIVATE
        Ludus::FoundationBase
        Ludus::FoundationLogging
        ludus_editor_document_core
        Ludus::AudioContent
        ludus_editor_file_write
        ludus_editor_crash_diagnostics
)
ludus_apply_project_defaults(ludus_editor_core)

if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    # Nonblocking texture readback for the texture viewer, pixel inspection and the viewport's readback fallback.
    # It needs only the RHI, so its tests drive it on the reference backend, which can refuse a submission.
    add_library(ludus_editor_texture_readback STATIC
        src/internal/offscreen_frame_reader.h src/offscreen_frame_reader.cpp
        src/internal/render_target_reader.h src/render_target_reader.cpp)
    target_include_directories(ludus_editor_texture_readback PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(ludus_editor_texture_readback PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_editor_texture_readback PUBLIC Qt6::Gui Ludus::GraphicsRhi Ludus::FoundationContainers
        Ludus::FoundationMath Ludus::FoundationProfiling)
    # Depth readback packs Depth32Float bits into an RGBA8 attachment.
    ludus_compile_shader(TARGET ludus_editor_texture_readback NAME editor_texture_depth_pack RASTER
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_depth_pack.lusl"
        VERTEX VertexMain FRAGMENT FragmentMain)
    ludus_apply_project_defaults(ludus_editor_texture_readback)
endif()

# The display images a viewport presents, and the graph's snapshots of them. They need only the RHI and
# renderer, so their tests drive them on the reference backend, which can refuse a submission.
add_library(ludus_editor_display_frames STATIC src/internal/viewport_frame_source.h src/viewport_frame_source.cpp)
set_target_properties(ludus_editor_display_frames PROPERTIES AUTOMOC ON)
target_include_directories(ludus_editor_display_frames PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ludus_editor_display_frames PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_display_frames PUBLIC Qt6::Core Ludus::GraphicsRenderer Ludus::GraphicsRhi
    Ludus::FoundationContainers Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_editor_display_frames)
if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    target_sources(ludus_editor_display_frames PRIVATE
        src/internal/graph_display_frames.h src/graph_display_frames.cpp)
    ludus_compile_renderer_shaders(TARGET ludus_editor_display_frames SHADERS
        renderer_selection_mask renderer_selection_outline)
endif()

# Bounded wall-clock viewport span recording. The application's profiling
# objects and every editor test executable's Catch2 entry point link it, so a
# test's `--trace-output` capture appends viewport spans in every editor
# configuration rather than only when the preview definitions reach the entry
# point.
add_library(ludus_editor_viewport_trace STATIC src/internal/viewport_trace.h src/viewport_trace.cpp)
target_include_directories(ludus_editor_viewport_trace PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ludus_editor_viewport_trace PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_viewport_trace
    PUBLIC
        Qt6::Core
        Ludus::FoundationBase
        Ludus::FoundationContainers
    PRIVATE
        Ludus::FoundationProfiling
)
ludus_apply_project_defaults(ludus_editor_viewport_trace)

# The preview's standalone shadow frame needs only the renderer and RHI, so its tests drive it on
# the reference backend, which can refuse a submission; the editor's own tests use a real adapter.
add_library(ludus_editor_shadow_frame STATIC src/internal/preview_shadow_frame.h src/preview_shadow_frame.cpp)
target_include_directories(ludus_editor_shadow_frame PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(ludus_editor_shadow_frame PUBLIC Ludus::GraphicsRenderer Ludus::GraphicsRhi
    PRIVATE Ludus::FoundationBase)
ludus_apply_project_defaults(ludus_editor_shadow_frame)

# The game-controller reader of this platform and the button mappings of all of them. The mappings include no
# platform header, so every test host checks each one.
add_library(ludus_editor_game_controller STATIC
    src/internal/game_controller.h src/game_controller.cpp
    src/internal/game_controller_mapping.h src/game_controller_mapping.cpp)
target_include_directories(ludus_editor_game_controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(ludus_editor_game_controller PUBLIC Ludus::FoundationBase Ludus::FoundationContainers)
if(EMSCRIPTEN)
    target_sources(ludus_editor_game_controller PRIVATE src/game_controller_web.cpp)
elseif(APPLE)
    target_sources(ludus_editor_game_controller PRIVATE
        src/internal/game_controller_macos.h src/game_controller_macos.mm)
    target_link_libraries(ludus_editor_game_controller PUBLIC "-framework Foundation" "-framework GameController")
elseif(WIN32)
    # The reader loads XInput itself, so the Editor also starts where Windows lacks it.
    target_sources(ludus_editor_game_controller PRIVATE src/game_controller_windows.cpp)
    target_link_libraries(ludus_editor_game_controller PRIVATE Ludus::FoundationTime)
    ludus_configure_win32_target(ludus_editor_game_controller)
else()
    target_sources(ludus_editor_game_controller PRIVATE src/game_controller_linux.cpp)
    target_compile_definitions(ludus_editor_game_controller PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_editor_game_controller PRIVATE Ludus::FoundationTime Qt6::Core)
endif()
ludus_apply_project_defaults(ludus_editor_game_controller)

set(editor_profiling_sources
    src/internal/graphics_capture_controller.h src/graphics_capture_controller.cpp
    src/internal/graphics_capture_panel.h src/graphics_capture_panel.cpp
    src/internal/hosted_capture_client.h src/hosted_capture_client.cpp
    src/internal/hosted_profiling_session.h src/hosted_profiling_session.cpp
    src/internal/profiling_controller.h src/profiling_controller.cpp
    src/internal/profiling_panel.h src/profiling_panel.cpp
    src/internal/gpu_recording.h src/gpu_recording.cpp
    src/internal/gpu_recording_dialog.h src/gpu_recording_dialog.cpp
    src/main_window_profiling.cpp)

# The tree-sitter runtime and grammars for the syntax service (ADR 0026), built natively and for
# the browser.
include(cmake/EditorTreeSitter.cmake)
ludus_editor_add_tree_sitter()

# Reusable private text presentation and async native assistance; no renderer link.
add_library(ludus_editor_code STATIC
    src/internal/code_navigation.h src/code_navigation.cpp src/internal/mouse_history_buttons.h
    src/internal/code_navigation_results.h src/code_navigation_results.cpp
    src/internal/code_editor.h src/code_editor.cpp
    src/internal/code_literal_values.h src/code_literal_values.cpp
    src/internal/code_json_strings.h src/code_json_strings.cpp
    src/internal/code_reference_assistance.h src/code_reference_assistance.cpp
    src/internal/code_literal_adjustment.h src/code_literal_adjustment.cpp
    src/internal/code_editor_panel.h src/code_editor_panel.cpp
    src/internal/code_find_overlay.h src/code_find_overlay.cpp
    src/internal/code_change_markers.h src/code_change_markers.cpp
    src/internal/code_overview_ruler.h src/code_overview_ruler.cpp
    src/internal/code_language_registry.h src/code_language_registry.cpp
    src/internal/code_latency_probe.h src/code_latency_probe.cpp
    src/internal/code_file_limits.h
    src/internal/code_text_profile.h
    src/internal/code_text_detect.h src/code_text_detect.cpp
    src/internal/code_editor_config.h src/code_editor_config.cpp
    src/internal/code_file_document.h src/code_file_document.cpp
    src/internal/code_edit_set.h src/code_edit_set.cpp
    src/internal/code_conflict_banner.h src/code_conflict_banner.cpp
    src/internal/code_external_change_watch.h src/code_external_change_watch.cpp
    src/internal/code_recovery_journal.h src/code_recovery_journal.cpp
    src/internal/code_recovery_writer.h src/code_recovery_writer.cpp
    src/internal/code_document_registry.h src/code_document_registry.cpp
    src/internal/code_search_service.h src/code_search_service.cpp
    src/internal/search_tool_window.h src/search_tool_window.cpp
    src/internal/code_document_tab.h src/code_document_tab.cpp
    src/internal/code_editor_area.h src/code_editor_area.cpp
    src/internal/code_status_bar.h src/code_status_bar.cpp
    src/internal/luau_debug_adapter.h src/luau_debug_adapter.cpp
    src/internal/script_code_document.h src/script_code_document.cpp
    src/internal/code_syntax_highlighter.h src/code_syntax_highlighter.cpp
    src/internal/code_syntax_grammars.h
    src/internal/code_syntax_service.h src/code_syntax_service.cpp
    src/internal/code_diagnostic_callout.h src/code_diagnostic_callout.cpp
    src/internal/breadcrumb_text.h src/breadcrumb_text.cpp
    src/internal/code_structure_view.h src/code_structure_view.cpp
    src/internal/code_document.h src/internal/code_edit_scope.h
    src/internal/code_text.h src/code_text.cpp
    src/internal/code_keymap.h src/code_keymap.cpp
    src/internal/editor_commands.h src/editor_commands.cpp
    src/internal/code_multi_cursor.h src/code_multi_cursor.cpp
    src/internal/code_document_controller.h src/code_document_controller.cpp
    src/internal/code_formatter.h src/code_formatter.cpp
    src/internal/code_whitespace_map.h src/code_whitespace_map.cpp
    src/internal/code_format_repair.h src/code_format_repair.cpp
    src/internal/lusl_formatting.h src/lusl_formatting.cpp
    src/internal/slang_formatting.h src/slang_formatting.cpp
    src/internal/shader_format_result.h src/shader_format_result.cpp
    src/internal/automatic_shader_format.h src/automatic_shader_format.cpp
    src/internal/shader_formatting.h src/shader_formatting.cpp
    src/internal/shader_style_preview.h src/shader_style_preview.cpp src/shader_style_draft.cpp
    src/internal/shader_style_inspector.h src/shader_style_inspector.cpp
    src/internal/language_profiles.h src/language_profiles.cpp
    src/internal/in_process_language_server.h
    src/internal/lusl_language_server.h src/lusl_language_server.cpp
    src/internal/language_positions.h src/language_positions.cpp
    src/internal/language_requests.h src/language_requests.cpp
    src/internal/language_client.h src/language_client.cpp
    src/internal/debug_inspection.h src/debug_inspection.cpp
    src/internal/dap_client.h src/dap_client.cpp
    src/internal/code_semantic_layers.h src/code_semantic_layers.cpp
    src/internal/code_references_window.h src/code_references_window.cpp
    src/internal/code_snippet.h src/code_snippet.cpp
    src/internal/code_snippet_session.h src/code_snippet_session.cpp
    src/internal/code_workspace_edit.h src/code_workspace_edit.cpp
    src/internal/code_workspace_edit_preview.h src/code_workspace_edit_preview.cpp
    src/internal/code_actions.h src/code_actions.cpp
    src/internal/fuzzy_match.h src/fuzzy_match.cpp
    src/internal/code_completion_sources.h src/code_completion_sources.cpp
    src/internal/code_completion_ranking.h src/code_completion_ranking.cpp
    src/internal/code_assistance.h src/code_assistance.cpp
    src/internal/script_language_service.h src/script_language_service.cpp
    src/internal/native_code_workspace.h src/native_code_workspace.cpp)
file(READ "${PROJECT_SOURCE_DIR}/config/tool_versions.json" editor_tool_versions)
string(JSON editor_clangd_version GET "${editor_tool_versions}" minimum clang)
string(JSON editor_formatter_version GET "${editor_tool_versions}" minimum clang-format)
string(JSON editor_stylua_version GET "${editor_tool_versions}" script_editor stylua version)
string(JSON editor_luau_lsp_version GET "${editor_tool_versions}" script_editor luau-lsp version)
get_filename_component(editor_compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
set(editor_formatter_program "${editor_compiler_directory}/clang-format${CMAKE_EXECUTABLE_SUFFIX}")
set(editor_clangd_program "${editor_compiler_directory}/clangd${CMAKE_EXECUTABLE_SUFFIX}")
if(EMSCRIPTEN)
    set(editor_clangd_program "")
    set(editor_formatter_program "")
endif()
configure_file(src/internal/formatter_config.h.in
    generated/ludus_editor_formatter_config.h @ONLY)
foreach(query IN ITEMS highlights folds indents locals textobjects)
    set(query_path "${PROJECT_SOURCE_DIR}/config/code-languages/lusl/${query}.scm")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${query_path}")
    file(READ "${query_path}" lusl_${query})
endforeach()
configure_file(src/internal/lusl_syntax_queries.h.in generated/ludus_editor_lusl_queries.h @ONLY)
target_include_directories(ludus_editor_code PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
set_target_properties(ludus_editor_code PROPERTIES AUTOMOC ON)
target_include_directories(ludus_editor_code PRIVATE src)
target_compile_definitions(ludus_editor_code PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_code PUBLIC Qt6::Widgets Ludus::FoundationContainers
    PRIVATE Ludus::FoundationBase Ludus::FoundationMath Ludus::FoundationProfiling Ludus::FoundationStrings
    ludus_editor_file_write)
# LUSL coloring and formatting use the LUSL compiler library in process, natively and in the browser.
target_link_libraries(ludus_editor_code PRIVATE Ludus::ShaderLanguage)
# `luslc lsp`'s language service, which the browser Editor runs in process.
target_link_libraries(ludus_editor_code PRIVATE ludus_lusl_language_service)
# The syntax service's parsers; tree-sitter types stay inside the editor's syntax worker.
target_link_libraries(ludus_editor_code PRIVATE ludus_editor_tree_sitter)
if(NOT EMSCRIPTEN)
    target_link_libraries(ludus_editor_code PRIVATE Qt6::Concurrent)
endif()
ludus_apply_project_defaults(ludus_editor_code)

# --- Editor application ------------------------------------------------------
option(LUDUS_EDITOR_CRASH_CAPTURE "Capture macOS editor crashes using a bundled external Crashpad handler" ${APPLE})
set(LUDUS_EDITOR_SENTRY_DSN "team" CACHE STRING "macOS Editor crash destination (team, a public HTTPS Sentry DSN, or empty for local capture)")
if(LUDUS_EDITOR_CRASH_CAPTURE)
    if(NOT APPLE OR EMSCRIPTEN)
        message(FATAL_ERROR "LUDUS_EDITOR_CRASH_CAPTURE currently supports native macOS only")
    endif()
    ludus_editor_add_crash_capture()
    # Retain source locations in engine frames as well as app frames in optimized
    # distributions. This build-only interface is never exported to SDK consumers.
    target_compile_options(ludus_project_options INTERFACE "$<$<CONFIG:Release,MinSizeRel>:-g>")
endif()
# --- Shared editor objects ---------------------------------------------------
# The editor and its test executables once listed the same sources, so a shared
# source compiled once per executable (render-graph sources five times). Each
# OBJECT library below compiles its sources once, and every executable that
# names it links the same objects, exactly as if it had compiled them itself.
# A source belongs here only when it preprocesses identically for all of its
# consumers. Sources whose configuration differs between executables stay in
# each of them: main_window.cpp (crash capture), renderer_workspace.cpp,
# renderer_workspace_resources.cpp, renderer_workspace_scene_domains.cpp, renderer_workspace_world_data.cpp and
# render_graph_defaults.cpp in the configuration tests (no GPU preview), and the browser scheduler's content jobs.
# Object libraries pass their objects only to targets that link them directly,
# so each executable names every library it uses. The build-graph check
# (tools/check_build_graph.py) rejects a source compiled by several targets.
function(ludus_editor_add_objects target)
    add_library(${target} OBJECT ${ARGN})
    set_target_properties(${target} PROPERTIES AUTOMOC ON)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(${target} PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    ludus_apply_project_defaults(${target})
endfunction()

# The render-graph document, templates, node models and live build.
ludus_editor_add_objects(ludus_editor_render_graph_model
    src/internal/render_graph_document.h src/internal/render_graph_source.h src/render_graph_document.cpp
    src/internal/render_graph_node_ports.h src/render_graph_node_ports.cpp
    src/internal/render_graph_configuration_template.h src/render_graph_configuration_template.cpp
    src/render_graph_visibility_template.cpp src/render_graph_compute_template.cpp
    src/render_graph_line_sampling_template.cpp src/render_graph_point_line_template.cpp
    src/render_graph_node_transfer.cpp src/render_graph_configuration_interface.cpp
    src/internal/render_graph_script_files.h src/internal/render_graph_script_storage.h src/render_graph_script_storage.cpp
    src/internal/render_graph_scripts.h src/render_graph_scripts.cpp
    src/internal/render_graph_variables.h src/render_graph_variables.cpp
    src/internal/render_logic_catalog.h src/render_logic_catalog.cpp
    src/internal/render_logic_sources.h src/render_logic_sources.cpp
    src/internal/render_logic_tables.h src/render_logic_tables.cpp
    src/internal/render_graph_light_transport.h src/render_graph_light_transport.cpp
    src/internal/render_graph_scene_domains.h src/render_graph_scene_domains.cpp
    src/internal/render_graph_shader_creation.h src/render_graph_shader_cleanup.cpp src/render_graph_shader_creation.cpp
    src/internal/render_graph_shader_entries.h src/render_graph_shader_entries.cpp
    src/render_graph_entry_assignment.cpp
    src/internal/render_graph_shader_includes.h src/render_graph_shader_includes.cpp
    src/internal/render_graph_lusl_context.h src/render_graph_lusl_context.cpp
    src/internal/render_graph_lusl_headers.h src/render_graph_lusl_headers.cpp
    src/internal/render_graph_lusl_record.h src/render_graph_lusl_record.cpp
    src/internal/render_graph_shader_move.h src/render_graph_shader_move.cpp
    src/internal/render_graph_shader_transfer.h src/render_graph_shader_transfer.cpp
    src/internal/render_graph_shader_usages.h src/render_graph_shader_usages.cpp
    src/render_graph_scene_authoring.cpp src/internal/render_graph_scene_bundle.h src/render_graph_scene_bundle.cpp
    src/render_graph_techniques.cpp
    src/internal/render_graph_pipeline_node.h src/internal/render_graph_upscale_node.h
    src/render_graph_pipeline_node.cpp src/render_graph_upscale_node.cpp
    src/internal/render_graph_comment_frame.h src/render_graph_comment_frame.cpp
    src/internal/render_graph_wire_routes.h src/render_graph_wire_routes.cpp
    src/internal/render_graph_live_build.h src/render_graph_live_build.cpp
    src/internal/render_graph_options.h src/render_graph_options.cpp
    src/internal/render_graph_provider_binding.h src/render_graph_provider_binding.cpp
    src/internal/render_graph_provider_inventory.h src/render_graph_provider_inventory.cpp
    src/internal/render_graph_shader_interface.h src/render_graph_shader_interface.cpp
    src/internal/render_graph_shader_structs.h src/render_graph_shader_structs.cpp
    src/internal/render_graph_shader_edits.h src/render_graph_shader_edits.cpp)
target_link_libraries(ludus_editor_render_graph_model PUBLIC Qt6::Core Qt6::Widgets
    Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationStrings Ludus::RenderGraphFormat
    Ludus::RenderCallbacks
    # LUSL shader contexts read Buffer records with the LUSL front end.
    PRIVATE ludus_editor_file_write Ludus::ShaderLanguage)

# Editor-private curve/surface authoring adapters (curves and surfaces G5):
# a Qt-free document/undo, async prepare job, transactional preview and cursor
# reload built on the existing owners. Links the cooked-geometry codecs.
ludus_editor_add_objects(ludus_editor_geometry_model
    src/internal/geometry_document.h src/geometry_document.cpp)
target_link_libraries(ludus_editor_geometry_model PUBLIC
    Ludus::GeometryContent Ludus::GeometryFormat Ludus::FoundationGeometry Ludus::Content
    Ludus::FoundationContainers Ludus::FoundationMath)

# The render-graph canvas, its view state, diagnostics and execution plan.
ludus_editor_add_objects(ludus_editor_render_graph_canvas
    src/internal/render_graph_canvas.h
    src/render_graph_canvas.cpp src/render_graph_resources.cpp src/render_graph_canvas_feedback.cpp
    src/internal/render_graph_shader_explorer.h src/render_graph_shader_explorer.cpp
    src/internal/render_graph_stage_bar.h src/render_graph_stage_bar.cpp
    src/internal/render_graph_shader_navigation.h src/render_graph_shader_navigation.cpp
    src/internal/render_graph_pass_bindings.h src/render_graph_pass_bindings.cpp
    src/internal/render_graph_resource_repair.h src/render_graph_resource_repair.cpp
    src/internal/render_graph_availability.h src/render_graph_availability.cpp
    src/internal/render_graph_navigation.h src/render_graph_navigation.cpp
    src/internal/render_graph_new_input.h src/render_graph_new_input.cpp
    src/internal/render_graph_minimap.h src/render_graph_minimap.cpp
    src/internal/render_graph_diagnostics.h src/render_graph_diagnostics.cpp
    src/internal/render_graph_execution_plan.h src/render_graph_execution_plan.cpp
    src/internal/render_graph_plan_resource_uses.h src/render_graph_plan_resource_uses.cpp
    src/internal/render_graph_layout.h src/render_graph_layout.cpp
    src/internal/render_graph_comments.h src/render_graph_comments.cpp
    src/internal/render_graph_reroutes.h src/render_graph_reroutes.cpp
    src/internal/render_graph_resource_inspection.h src/render_graph_resource_inspection.cpp
    src/render_graph_resource_resolution.cpp
    src/internal/render_graph_view_state.h src/internal/render_graph_history.h src/render_graph_history.cpp
    src/internal/render_graph_configuration_editor.h src/render_graph_configuration_editor.cpp
    src/internal/render_graph_pipeline.h src/render_graph_pipeline.cpp src/render_graph_entry_controls.cpp
    src/internal/render_graph_job.h src/render_graph_job.cpp
    src/internal/error_list.h src/error_list.cpp)
target_link_libraries(ludus_editor_render_graph_canvas
    PUBLIC ludus_editor_render_graph_model ludus_editor_presentation Ludus::RenderGraphFormat
    PRIVATE Ludus::FoundationProfiling ludus_editor_viewport_trace
        # The Error List reads the renderer's warning codes and calls nothing.
        "$<COMPILE_ONLY:Ludus::GraphicsRenderer>")

# File names, icons and the appearance their colours follow, shared by the explorers, content browser and Renderer tab.
ludus_editor_add_objects(ludus_editor_presentation
    src/internal/path_text.h src/path_text.cpp
    src/internal/flow_layout.h src/flow_layout.cpp
    src/internal/panel_layout.h src/panel_layout.cpp
    src/internal/property_panel_fit.h src/property_panel_fit.cpp
    src/internal/disclosure_button.h src/disclosure_button.cpp
    src/internal/graph_properties_layout.h src/graph_properties_layout.cpp
    src/internal/chip_strip.h src/chip_strip.cpp
    src/internal/action_strip.h src/action_strip.cpp
    src/internal/editor_icons.h src/editor_icons.cpp
    src/internal/theme_fonts.h src/theme_fonts.cpp
    src/internal/theme_preferences.h src/theme_preferences.cpp
    src/internal/tooltip_text.h src/tooltip_text.cpp)
target_link_libraries(ludus_editor_presentation PUBLIC Qt6::Widgets Ludus::FoundationBase Ludus::FoundationContainers)
target_link_libraries(ludus_editor_presentation PRIVATE Ludus::FoundationMath)

# World Data authoring: the project's declarations, their packed preview and window. It reads the World through
# WorldDataWorld, so tests link this library without the World workspace.
ludus_editor_add_objects(ludus_editor_world_data
    src/internal/world_data_declaration.h src/world_data_declaration.cpp
    src/internal/world_data_document.h src/world_data_document.cpp
    src/internal/world_data_editor.h src/world_data_editor.cpp
    src/internal/world_data_graph_host.h src/world_data_graph_host.cpp
    src/internal/world_data_host.h
    src/internal/world_data_live_set.h src/world_data_live_set.cpp
    src/internal/world_data_mapping.h src/world_data_mapping.cpp
    src/internal/world_data_pages.h src/world_data_pages.cpp src/world_data_mapping_page.cpp
    src/internal/world_data_preview.h src/world_data_preview.cpp
    src/internal/world_data_render_state.h src/internal/world_data_world.h)
target_link_libraries(ludus_editor_world_data
    PUBLIC ludus_editor_render_graph_canvas ludus_editor_render_graph_model ludus_editor_presentation ludus_editor_core
           Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationParsingJson
           Ludus::RenderScriptStaging Ludus::WorldData
    PRIVATE ludus_editor_file_write Ludus::SceneFormat "$<COMPILE_ONLY:Ludus::GameplayWeather>")

# The Renderer tab's authoring panels that need no viewport device. The
# workspace class itself (renderer_workspace.cpp) compiles with each preview
# configuration and is not part of this library.
ludus_editor_add_objects(ludus_editor_render_graph_authoring
    src/renderer_workspace_selection.cpp src/renderer_workspace_node_details.cpp
    src/renderer_workspace_light_transport.cpp
    src/renderer_workspace_buffer_sizing.cpp
    src/renderer_workspace_shader_tabs.cpp
    src/renderer_workspace_shader_move.cpp
    src/renderer_workspace_provider_library.cpp
    src/renderer_workspace_shader_navigation.cpp
    src/internal/render_graph_json_references.h src/render_graph_json_references.cpp
    src/renderer_workspace_availability.cpp
    src/renderer_workspace_scripts.cpp src/renderer_workspace_logic.cpp
    src/internal/render_graph_luminaire_coverage.h src/render_graph_luminaire_coverage.cpp
    src/internal/world_lighting_coverage.h src/world_lighting_coverage.cpp
    src/renderer_workspace_resolution.cpp
    src/internal/graph_bindings.h src/graph_bindings.cpp
    src/internal/graph_bindings_document.h src/graph_bindings_document.cpp
    src/internal/render_logic_session.h src/render_logic_session.cpp
    src/internal/render_script_session.h src/render_script_session.cpp
    src/internal/render_script_actions.h src/render_script_actions.cpp
    src/internal/render_script_controller.h src/render_script_controller.cpp
    src/internal/render_logic_actions.h src/render_logic_actions.cpp
    src/internal/render_logic_dialogs.h src/render_logic_dialogs.cpp
    src/internal/render_logic_panel.h src/render_logic_panel.cpp
    src/internal/render_result_capture.h src/render_result_capture.cpp
    src/internal/render_result_dialogs.h src/render_result_dialogs.cpp
    src/internal/render_script_operations.h src/render_script_operations.cpp
    src/internal/render_script_panel.h src/render_script_panel.cpp
    src/internal/render_script_sources.h src/render_script_sources.cpp
    src/internal/render_script_worker.h src/render_script_worker.cpp
    src/internal/render_graph_creation.h src/render_graph_creation.cpp
    src/internal/new_render_graph_dialog.h src/new_render_graph_dialog.cpp
    src/internal/render_graph_template_registry.h src/render_graph_template_registry.cpp
    src/internal/render_graph_quick_add.h src/render_graph_quick_add.cpp
    src/internal/render_graph_quick_add_graphs.h src/render_graph_quick_add_graphs.cpp
    src/internal/render_graph_settings_editor.h src/render_graph_settings_editor.cpp
    src/internal/render_graph_light_transport_editor.h src/render_graph_light_transport_editor.cpp
    src/internal/render_graph_scene_domains_editor.h src/render_graph_scene_domains_editor.cpp
    src/internal/render_graph_scene_participation.h src/render_graph_scene_participation.cpp
    src/internal/render_graph_shader_assistance.h src/render_graph_shader_assistance.cpp
    src/internal/render_graph_shader_usages_window.h src/render_graph_shader_usages_window.cpp
    src/internal/render_graph_shader_explorer_window.h src/render_graph_shader_explorer_window.cpp
    src/internal/render_graph_provider_library_window.h src/render_graph_provider_library_window.cpp
    src/internal/render_graph_preview_sources.h src/render_graph_preview_sources.cpp
    src/internal/render_graph_shader_target_window.h src/render_graph_shader_target_window.cpp
    src/internal/render_graph_target_code.h src/render_graph_target_code.cpp
    src/internal/render_graph_source_watch.h src/render_graph_source_watch.cpp
    src/internal/render_graph_code_document.h src/render_graph_code_document.cpp
    src/internal/render_graph_resolution_settings.h src/render_graph_resolution_settings.cpp
    src/internal/project_rendering_settings.h src/project_rendering_settings.cpp
    src/internal/render_graph_node_details.h src/render_graph_node_details.cpp
    src/internal/render_graph_recovery_store.h src/render_graph_recovery_store.cpp
    src/internal/render_graph_recovery.h src/render_graph_recovery.cpp
    src/internal/external_code_editor.h src/external_code_editor.cpp
    src/internal/viewport_frame_pump.h src/viewport_frame_pump.cpp)
# The workspace borrows viewport types, but these sources never call their compiled
# implementations; the configuration tests link them without the renderer.
target_link_libraries(ludus_editor_render_graph_authoring
    PUBLIC
        ludus_editor_render_graph_canvas ludus_editor_presentation ludus_editor_core ludus_editor_code
        Ludus::FoundationProfiling Ludus::RenderCallbacks
    PRIVATE
        "$<COMPILE_ONLY:Ludus::GraphicsRenderer>" "$<COMPILE_ONLY:Ludus::GameplayCamera>"
        "$<COMPILE_ONLY:Ludus::GraphicsSprites>"
        "$<COMPILE_ONLY:Ludus::Resources>" "$<COMPILE_ONLY:Ludus::GameplayTraversal>")

# The content browser, its catalog and imports.
ludus_editor_add_objects(ludus_editor_content
    src/internal/content_browser.h src/content_catalog_model.cpp src/content_import.cpp src/content_workspace.cpp
    $<$<NOT:$<BOOL:${EMSCRIPTEN}>>:src/vorbis_import.cpp>
    src/internal/content_types.h src/content_types.cpp src/content_filter.cpp src/content_asset_catalog.cpp
    src/internal/content_thumbnails.h src/content_thumbnails.cpp
    src/internal/cooked_content_watch.h src/cooked_content_watch.cpp
    src/internal/state_view.h src/state_view.cpp
    src/editor_files.cpp src/internal/scene_archive.h src/scene_archive.cpp
    src/internal/browser_folder.h src/browser_folder.cpp
    $<$<BOOL:${EMSCRIPTEN}>:src/browser_host_folder.cpp>)
# Thumbnails decode cooked SceneFormat texture records; the scene catalog limits come from SceneCook's header only.
target_link_libraries(ludus_editor_content PUBLIC ludus_editor_presentation Qt6::Core Qt6::Widgets
    Ludus::AudioContent Ludus::FoundationFilesystem Ludus::FoundationMath Ludus::SceneFormat ludus_stb_image
    PRIVATE "$<COMPILE_ONLY:Ludus::SceneCook>")
# Share the production scheduler with its native recovery test. The cooperative
# scheduler test compiles the same source in its own variant.
ludus_editor_add_objects(ludus_editor_content_jobs src/content_jobs.cpp)
target_link_libraries(ludus_editor_content_jobs PRIVATE "$<COMPILE_ONLY:ludus_editor_content>")

ludus_editor_add_objects(ludus_editor_project_explorer
    src/internal/project_explorer.h src/project_explorer.cpp
    src/internal/project_files.h src/project_files.cpp
    src/internal/project_restore.h src/project_restore.cpp)
target_link_libraries(ludus_editor_project_explorer PUBLIC ludus_editor_presentation)

ludus_editor_add_objects(ludus_editor_document_well src/internal/document_well.h src/document_well.cpp
                         src/internal/tab_modified.h src/internal/rendering_layouts.h src/rendering_layouts.cpp)
target_link_libraries(ludus_editor_document_well PUBLIC Qt6::Widgets Ludus::FoundationBase Ludus::FoundationContainers)

if(NOT EMSCRIPTEN AND (LUDUS_EDITOR_RENDER_PREVIEW OR LUDUS_BUILD_TESTS))
    ludus_editor_add_objects(ludus_editor_texture_display
        src/internal/texture_comparison.h src/texture_comparison.cpp
        src/internal/texture_display_conversion.h src/texture_display_conversion.cpp)
    target_link_libraries(ludus_editor_texture_display PUBLIC Qt6::Widgets
        Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationProfiling)
endif()
if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    # Light Transformer encoder asset checks for the preview and their unit test.
    ludus_editor_add_objects(ludus_editor_light_transformer_setup
        src/internal/light_transformer_preview_setup.h src/light_transformer_preview_setup.cpp)
    target_link_libraries(ludus_editor_light_transformer_setup PUBLIC Qt6::Core Ludus::GraphicsRenderer
        Ludus::FoundationMath)
endif()
if(APPLE)
    ludus_editor_add_objects(ludus_editor_accessibility src/qt_accessibility_macos.mm)
    target_link_libraries(ludus_editor_accessibility PUBLIC Qt6::Widgets Ludus::FoundationBase "-framework AppKit")
endif()

# Everything else the editor application and its main test executable share:
# workspaces, viewport, previews and their compiled shaders. The executables
# add only main.cpp or their tests, and main_window.cpp.
ludus_editor_add_objects(ludus_editor_application
    ${editor_profiling_sources}
    src/internal/project_save_conflict_dialog.h src/project_save_conflict_dialog.cpp
    src/internal/render_load_job.h
    src/render_load_job.cpp
    src/internal/render_preview.h
    src/internal/render_panel.h
    src/internal/preview_viewport.h
    ${editor_viewport_sources}
    src/render_scene.cpp
    src/internal/world_camera.h
    src/world_camera.cpp
    src/internal/world_static_groom.h src/world_static_groom.cpp
    src/render_graph_luminaire_world.cpp
    src/world_lighting_scene.cpp
    src/render_preview.cpp
    src/preview_gpu_generation.cpp
    src/internal/preview_gpu_generation.h
    src/preview_sprites.cpp
    src/internal/preview_sprites.h
    src/viewport_reference_capture.cpp
    src/internal/viewport_reference_capture.h
    src/reference_display_pass.cpp
    src/internal/reference_display_pass.h
    src/reference_comparison.cpp
    src/internal/reference_comparison.h
    src/reference_capture_window.cpp
    src/internal/rt1_ray_path_view.h
    src/rt1_ray_path_view.cpp
    src/internal/reference_capture_window.h
    src/captured_image_view.cpp
    src/internal/captured_image_view.h
    src/internal/preview_shader_set.h
    src/preview_shader_set.cpp
    src/internal/preview_shading.h
    src/preview_shading.cpp
    src/internal/viewport_statistics.h
    src/viewport_statistics.cpp
    src/editor_camera_controller.cpp
    src/static_lighting_job.cpp
    src/internal/static_lighting_job.h
    src/world_surface_bake.cpp
    src/internal/world_surface_bake.h
    src/preview_area_lights.cpp
    src/internal/preview_area_lights.h
    src/render_panel.cpp
    src/internal/level_workspace.h
    src/level_workspace.cpp
    src/internal/scene_placement.h
    src/scene_placement.cpp
    src/internal/light_switches.h
    src/light_switches.cpp
    src/internal/import_report.h
    src/import_report.cpp
    src/internal/world_workspace.h
    src/internal/world_property_editor.h
    src/internal/caption_label.h
    src/caption_label.cpp
    src/internal/world_list_fit.h
    src/world_list_fit.cpp
    src/internal/world_lights_panel.h
    src/world_lights_panel.cpp
    src/internal/material_isolated_preview.h
    src/material_isolated_preview.cpp
    src/internal/world_material_document.h
    src/world_material_document.cpp
    src/internal/world_material_creation.h
    src/world_material_creation.cpp
    src/internal/world_materials_panel.h
    src/world_materials_panel.cpp
    src/internal/world_camera_panel.h
    src/world_camera_panel.cpp
    src/internal/world_map.h
    src/world_map.cpp
    src/internal/world_map_view.h
    src/world_map_view.cpp
    src/world_map_editing.cpp
    src/builtin_world.cpp
    src/internal/world_celestial_light.h src/world_celestial_light.cpp
    src/internal/world_light_flicker.h src/world_light_flicker.cpp
    src/internal/world_climate.h src/world_climate.cpp
    src/internal/world_climate_generation.h src/world_climate_generation.cpp
    src/internal/world_climate_generator.h src/world_climate_generator.cpp
    src/internal/world_climate_terrain.h src/world_climate_terrain.cpp
    src/internal/world_environment_panel.h src/world_environment_panel.cpp
    src/internal/world_wind_fields.h src/world_wind_fields.cpp
    src/internal/world_wind_preview.h src/world_wind_preview.cpp
    src/internal/world_weather_start.h src/world_weather_start.cpp
    src/internal/world_environment_comparison.h src/world_environment_comparison.cpp
    src/internal/world_environment_session.h src/world_environment_session.cpp
    src/internal/world_environment_comparison_panel.h src/world_environment_comparison_panel.cpp
    src/internal/world_earth_location.h src/world_earth_location.cpp
    src/internal/world_earth_time_field.h src/world_earth_time_field.cpp
    src/internal/world_earth_time_zone.h src/world_earth_time_zone.cpp
    src/playable_world.cpp
    src/internal/device_world_capture.h src/device_world_capture.cpp
    src/internal/world_cells.h src/world_cells.cpp
    src/internal/world_cell_sources.h src/world_cell_sources.cpp
    src/world_ambience.cpp
    src/internal/world_ambience_zones.h src/world_ambience_zones.cpp
    src/internal/world_ambience_generation.h src/world_ambience_generation.cpp
    src/internal/world_ambience_route_plot.h src/world_ambience_route_plot.cpp
    src/internal/world_ambience_route_panel.h src/world_ambience_route_panel.cpp
    src/internal/world_ambience_zone_fields.h src/world_ambience_zone_fields.cpp
    src/internal/world_ambience_zones_dialog.h src/world_ambience_zones_dialog.cpp
    src/internal/world_ambience_dialog.h
    src/world_ambience_dialog.cpp
    src/cooked_world_lighting.cpp
    src/world_play_behavior.cpp
    src/world_switch_inspector.cpp
    src/world_play_sequence.cpp
    src/world_play_voxel.cpp
    src/world_parent_conflict.cpp
    src/world_document.cpp
    src/world_transform_parent.cpp
    src/world_project_tags.cpp
    src/world_query.cpp
    src/internal/world_document_data.h src/world_document_data.cpp
    src/internal/world_document_screens.h src/world_document_screens.cpp
    src/internal/world_renderable.h src/world_renderable.cpp
    src/internal/world_import_plan.h src/world_import_plan.cpp
    src/internal/world_visibility.h src/world_visibility.cpp
    src/world_properties.cpp
    src/world_property_editor.cpp
    src/internal/world_coverage.h
    src/world_coverage.cpp
    src/world_probe_volume.cpp
    src/world_terrain.cpp
    src/world_terrain_analysis.cpp
    src/world_terrain_sampled_heights.cpp
    src/world_terrain_editing.cpp
    src/world_terrain_probe.cpp
    src/internal/world_human.h
    src/world_human.cpp
    src/internal/world_human_cook.h
    src/world_human_cook.cpp
    src/internal/world_human_panel.h
    src/world_human_panel.cpp
    src/world_human_reroll.cpp
    src/internal/human_picture.h
    src/human_picture.cpp
    src/internal/human_pictures.h
    src/human_pictures.cpp
    src/internal/world_human_picker.h
    src/world_human_picker.cpp
    src/world_human_editing.cpp
    src/internal/world_voxel_panel.h
    src/world_voxel_panel.cpp
    src/internal/voxel_edit_session.h
    src/voxel_edit_session.cpp
    src/internal/voxel_asset_usage.h
    src/voxel_asset_usage.cpp
    src/internal/world_grid_save.h
    src/world_grid_save.cpp
    src/world_grid_recovery.cpp
    src/internal/world_terrain_geography.h
    src/world_terrain_geography.cpp
    src/internal/world_terrain_stroke.h
    src/internal/world_terrain_surface.h
    src/world_terrain_surface.cpp
    src/internal/world_settlements.h
    src/world_settlement_recipe.cpp
    src/world_settlements.cpp
    src/internal/world_settlement_editor.h
    src/world_settlement_editor.cpp
    src/internal/world_terrain_route_editor.h
    src/world_terrain_route_editor.cpp
    src/internal/world_terrain_routes.h
    src/world_terrain_routes.cpp
    src/internal/world_terrain_water_editor.h
    src/world_terrain_water_editor.cpp
    src/internal/world_terrain_waterways.h
    src/world_terrain_waterways.cpp
    src/internal/world_terrain_layers.h
    src/world_terrain_layers.cpp
    src/internal/world_terrain_repair.h
    src/internal/terrain_surface_sampler.h
    src/internal/world_terrain_landforms.h
    src/world_terrain_landforms.cpp
    src/internal/world_terrain_landform_editor.h
    src/world_terrain_landform_editor.cpp
    src/internal/world_terrain_materials.h
    src/world_terrain_materials.cpp
    src/internal/world_biome_dressing.h
    src/world_biome_dressing.cpp
    src/internal/world_terrain_cook.h
    src/world_terrain_cook.cpp
    src/internal/world_terrain_foliage_editor.h
    src/world_terrain_foliage_editor.cpp
    src/internal/world_foliage.h src/world_foliage.cpp
    src/internal/world_foliage_build.h
    src/internal/world_foliage_cook.h src/world_foliage_cook.cpp
    src/internal/world_foliage_scene.h src/world_foliage_scene.cpp
    src/internal/world_foliage_species.h src/world_foliage_species.cpp
    src/world_aperture.cpp
    src/internal/world_planar_mask.h
    src/world_planar_mask.cpp
    src/internal/world_planar_construction.h
    src/internal/world_planar_screen.h
    src/world_planar_screen.cpp
    src/internal/world_strip.h src/world_strip.cpp
    src/internal/world_strip_panel.h src/world_strip_panel.cpp
    src/internal/viewport_strip.h src/viewport_strip.cpp
    src/internal/world_virtual_detector.h
    src/world_virtual_detector.cpp
    src/internal/world_absorbing_medium.h
    src/world_absorbing_medium.cpp
    src/internal/world_demo_support.h
    src/world_demo_support.cpp
    src/internal/material_inspection.h
    src/material_inspection.cpp
    src/internal/material_scattering_check.h
    src/material_scattering_check.cpp
    src/internal/inspector_fields.h
    src/inspector_fields.cpp
    src/internal/inspector_section.h
    src/inspector_section.cpp
    src/internal/world_entity_search.h
    src/world_entity_search.cpp
    src/world_workspace.cpp
    src/world_workspace_switch.cpp src/world_workspace_variables.cpp
    src/internal/world_json_references.h
    src/world_json_references.cpp
    src/internal/luau_script_references.h
    src/luau_script_references.cpp
    src/internal/content_world_usages.h
    src/content_world_usages.cpp
    src/world_viewport_editing.cpp
    src/world_sequence_timeline.cpp
    src/world_sequence_editing.cpp
    src/sequence_generator.cpp
    src/sequence_document_session.cpp
    src/sequence_scene_adapter.cpp
    src/sequence_time_text.cpp
    src/sequence_timeline_view.cpp
    src/internal/world_sequence_timeline.h
    src/internal/sequence_document_session.h
    src/internal/sequence_scene_adapter.h
    src/internal/sequence_time_text.h
    src/internal/sequence_timeline_view.h
    src/internal/controller.h
    src/internal/configuration_workspace.h
    src/internal/main_window.h
    src/internal/audio_workspace.h
    src/internal/audio_preview.h
    src/internal/startup_sound.h
    src/startup_sound.cpp
    src/internal/script_workspace.h
    src/script_workspace.cpp
    src/script_debug_inspection.cpp
    src/internal/play_capture.h src/play_capture.cpp
    src/internal/play_capture_panel.h src/play_capture_panel.cpp
    src/internal/native_debug_workspace.h src/native_debug_workspace.cpp
    src/internal/renderer_workspace.h
    src/renderer_workspace.cpp
    src/renderer_workspace_resources.cpp
    src/renderer_workspace_scene_domains.cpp
    src/renderer_workspace_world_data.cpp
    src/internal/render_graph_defaults.h
    src/render_graph_defaults.cpp
    src/configuration_workspace.cpp
    src/configuration_workspace_project.cpp
    src/project_configuration.cpp
    src/audio_workspace.cpp
    src/score_editor.cpp
    src/internal/score_editor.h
    ${editor_audio_source}
    src/document_commands.cpp
    src/internal/editor_guides.h src/editor_guides.cpp
    src/main_window_layout.cpp
    src/main_window_tools.cpp
    src/main_window_rendering_layouts.cpp
    src/main_window_ci_pin.cpp
    src/main_window_release_engine.cpp
    src/main_window_play.cpp
    src/internal/play_progress.h
    src/play_progress.cpp
    src/play_sky_controls.cpp
    src/main_window_project_files.cpp
    src/main_window_graph_bindings.cpp
    src/main_window_world_data.cpp
    src/internal/graph_bindings_settings.h
    src/graph_bindings_settings.cpp
    src/internal/graph_binding_dialog.h
    src/graph_binding_dialog.cpp
    src/internal/recent_project_delegate.h
    src/recent_project_delegate.cpp
    src/internal/command_palette.h
    src/command_palette.cpp
    src/internal/edit_history.h
    src/edit_history.cpp
    src/internal/options_dialog.h
    src/options_dialog.cpp
    src/internal/render_graph_build_settings.h
    src/internal/timing_panel.h
    src/timing_panel.cpp
    src/project_setup_dialog.cpp
    src/project_creation_dialog.cpp
    src/internal/target_platforms.h
    src/target_platforms.cpp
    src/internal/play_start.h
    src/play_start.cpp
    src/internal/play_setup_dialog.h
    src/play_setup_dialog.cpp
    src/internal/device_demo_graph_state.h
    src/internal/play_on_device.h
    src/play_on_device.cpp
    src/internal/play_on_device_dialog.h
    src/play_on_device_dialog.cpp
    src/editor_style.cpp
    src/internal/editor_style.h
    src/workspace_style.cpp
    src/internal/settings_page.h
    src/settings_page.cpp
    src/internal/activity_chip.h
    src/activity_chip.cpp
    src/internal/notice_severity.h
    src/internal/notice_banner.h
    src/notice_banner.cpp
    src/internal/status_readiness.h
    src/status_readiness.cpp
    src/internal/window_size.h
    src/window_size.cpp
    src/internal/application_icon.h
    src/application_icon.cpp
    src/controller.cpp
    src/controller_play.cpp
)
# The Qt meta-object scan reads the application's sources and generated
# headers. Ninja already orders the generated inputs before the scan. Let
# it run while the libraries that the application links are still building.
if(CMAKE_GENERATOR STREQUAL "Ninja")
    set_target_properties(ludus_editor_application PROPERTIES AUTOGEN_ORIGIN_DEPENDS OFF)
endif()
target_link_libraries(ludus_editor_application
    PUBLIC
        ludus_editor_viewport_trace
        ludus_editor_shadow_frame
        ludus_editor_game_controller
        ludus_editor_render_graph_authoring
        ludus_editor_world_data
        ludus_editor_content
        ludus_editor_display_frames
        ludus_editor_project_explorer
        ludus_editor_document_well
        Ludus::RenderGraphFormat
        ludus_editor_core
        ludus_editor_code
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Ludus::FoundationBase
        Ludus::FoundationMemory
        Ludus::FoundationLogging
        Ludus::FoundationProfiling
        Ludus::FoundationTime
        Ludus::AudioContent
        Ludus::FoundationConfigJson
        Ludus::RuntimeConfiguration
        Ludus::RuntimeConfigurationSchemas
        Ludus::FoundationMath
        Ludus::GameplayCamera
        Ludus::PhysicalCameraSource
        Ludus::SequenceContent
        ludus_editor_file_write
        Ludus::GameplayWorld
        Ludus::GameplayPhysics
        Ludus::ContentVoxel
        Ludus::GraphicsRenderer
        # Sprites of a World whose game draws them, over the raster viewport.
        Ludus::GraphicsSprites
        Ludus::SpriteAtlas
        # Explore as Player uses the same walking controller as the built-in player.
        Ludus::GameplayTraversal
        Ludus::Resources
        Ludus::FoundationParsingJson
        Ludus::Platform
        Ludus::Input
        # Scene import, save and assembly run in process (no Python scene backend),
        # including the browser Editor's MEMFS copies.
        Ludus::SceneCook
        # Scene source apertures import as editable World aperture entities.
        Ludus::SceneSource
        Ludus::ContentTerrain
        # Painted World foliage cooks into the page sets a cooked scene carries.
        Ludus::FoliageCook
        # The Terrain panel states the cooked revision's cost against the landscape budget table.
        Ludus::WorldBudget
        # World cells: the partition cook and its manifest reader.
        Ludus::WorldCellCook
        # A World's authored climate is validated and cooked by the engine cooker, and the Environment tool
        # previews it with the weather runtime.
        Ludus::ContentWeather
        Ludus::GameplayWeather
        Ludus::GameplayPlayableWorld
        Ludus::ProceduralArchitecture
        Ludus::ProceduralClimate
        # Generated Human components cook in the preview, and Properties lists what their hair library offers.
        Ludus::ProceduralCharacter
        # Ambience zones: generated from biomes and water, and walked by the same mixer as the player's.
        Ludus::ContentAmbience
        Ludus::GameplayAmbience
        Ludus::ProceduralAmbience
        Ludus::ProceduralBiome
        Ludus::FoundationThreading
        ludus_stb_image
        # Lines of evaluated screens, for World Data.
        Ludus::WorldBoundaries
        # World documents share the version-2 record constants with their owner (object handles stage 3).
        Ludus::ContentIdentity)
if(NOT EMSCRIPTEN)
    target_link_libraries(ludus_editor_application PRIVATE Qt6::Concurrent Ludus::Midi)
    # The cook dialog runs on a worker, which the browser editor lacks.
    target_sources(ludus_editor_application PRIVATE
        src/internal/world_cells_dialog.h src/world_cells_dialog.cpp)
    if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Listen plays zones through the player's adapter, which has the native audio backends.
        target_sources(ludus_editor_application PRIVATE
            src/internal/world_ambience_audition.h src/world_ambience_audition.cpp)
        target_link_libraries(ludus_editor_application PRIVATE ludus_player_ambience)
        target_compile_definitions(ludus_editor_application PRIVATE LUDUS_EDITOR_AMBIENCE_AUDITION=1)
    endif()
    target_compile_definitions(ludus_editor_application PRIVATE
        "LUDUS_CONFIGURATION_VALIDATOR=\"$<TARGET_FILE:ludus_config>\""
        "LUDUS_CONFIGURATION_VALIDATOR_NAME=\"$<TARGET_FILE_NAME:ludus_config>\"")
    add_dependencies(ludus_editor_application ludus_config)
endif()
if(TARGET Qt6::Positioning AND NOT EMSCRIPTEN)
    target_link_libraries(ludus_editor_application PUBLIC Qt6::Positioning)
    target_compile_definitions(ludus_editor_application PRIVATE LUDUS_EDITOR_EARTH_POSITIONING=1)
endif()
if(EMSCRIPTEN)
    target_compile_definitions(ludus_editor_application PUBLIC LUDUS_EDITOR_BROWSER_PREVIEW=1 LUDUS_EDITOR_GPU_PREVIEW=1)
    target_sources(ludus_editor_application PRIVATE src/browser_viewport.cpp src/internal/browser_viewport.h)
    target_sources(ludus_editor_application PRIVATE
        src/browser_render_graph.cpp src/internal/browser_render_graph.h
        src/offscreen_frame_reader.cpp src/internal/offscreen_frame_reader.h
        src/render_graph_device_profile.cpp src/internal/render_graph_device_profile.h)
    target_link_libraries(ludus_editor_application PUBLIC Ludus::GraphicsRhi)
    ludus_compile_renderer_shaders(TARGET ludus_editor_application SHADERS
        renderer_flat renderer_composite renderer_material renderer_material_foliage_wind renderer_lit renderer_output renderer_shadow
        renderer_grid renderer_lit_shadow renderer_clustered_authored renderer_clustered_authored_shadow
        renderer_clustered_authored_foliage_wind renderer_clustered_authored_foliage_wind_shadow
        renderer_clustered_clear_coat_trial
        renderer_lit_debug renderer_lit_debug_shadow
        renderer_clustered_authored_debug renderer_clustered_authored_debug_shadow)
endif()
if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    target_link_libraries(ludus_editor_application PUBLIC ludus_editor_texture_readback)
    target_sources(ludus_editor_application PRIVATE
        src/reference_power_view.cpp
        src/wave_power.cpp
        src/wave_power_scene.cpp
        src/wave_power_view.cpp
        src/internal/wave_power.h
        src/detector_measurement.cpp
        src/detector_view.cpp
        src/detector_sweep.cpp
        src/detector_inspector.cpp
        src/internal/detector_sweep.h
        src/internal/detector_measurement.h
        src/world_power_budget.cpp
        src/world_power_budget_view.cpp
        src/internal/reference_power_view.h
        src/internal/world_power_budget.h)
    target_compile_definitions(ludus_editor_application PUBLIC LUDUS_EDITOR_NATIVE_PREVIEW=1 LUDUS_EDITOR_GPU_PREVIEW=1)
    target_sources(ludus_editor_application PRIVATE
        src/internal/live_camera.h src/live_camera.cpp
        src/internal/virtual_camera.h src/virtual_camera.cpp src/virtual_camera_window.cpp
        src/sequence_export.cpp
        src/celestial_time_lapse_window.cpp
        src/internal/celestial_time_lapse_window.h)
    target_link_libraries(ludus_editor_application PUBLIC ludus_editor_texture_display Ludus::GraphicsRhi Ludus::RuntimeSequenceCapture Qt6::Quick)
    if(APPLE)
        include(cmake/EditorPoseTracker.cmake)
    endif()
    if(WIN32)
        ludus_configure_win32_target(ludus_editor_application)
    endif()
    ludus_compile_renderer_shaders(TARGET ludus_editor_application SHADERS
        renderer_flat renderer_composite renderer_material renderer_material_foliage_wind renderer_lit renderer_output renderer_shadow
        renderer_overlay renderer_grid renderer_light_transformer_encoder)
    ludus_compile_renderer_shaders(TARGET ludus_editor_application SHADERS
        renderer_lit_shadow renderer_clustered renderer_clustered_shadow
        renderer_clustered_authored renderer_clustered_authored_shadow
        renderer_clustered_authored_foliage_wind renderer_clustered_authored_foliage_wind_shadow
        renderer_clustered_clear_coat_trial
        renderer_lit_debug renderer_lit_debug_shadow
        renderer_clustered_authored_debug renderer_clustered_authored_debug_shadow)
    ludus_editor_compile_render_graph_host(ludus_editor_application)
    ludus_editor_enable_shader_reload(ludus_editor_application)
    ludus_editor_enable_reference_queries(ludus_editor_application)
    # The tests read the same generated shader and graph headers as the objects they link.
    get_target_property(editor_include_directories ludus_editor_application INCLUDE_DIRECTORIES)
    foreach(directory IN LISTS editor_include_directories)
        if(directory MATCHES "/(ludus-shaders|ludus-graphs)/ludus_editor_application/")
            target_include_directories(ludus_editor_application INTERFACE "${directory}")
        endif()
    endforeach()
endif()
# Qt resources compiled once, like the sources above. Linking them as objects keeps
# each resource's registration (a static initializer) in every executable that names it.
function(ludus_editor_add_resource_objects target)
    add_library(${target} OBJECT)
    target_link_libraries(${target} PUBLIC Qt6::Core)
    ludus_apply_project_defaults(${target})
endfunction()
ludus_editor_add_resource_objects(ludus_editor_shader_api_resources)
ludus_editor_add_shader_api(ludus_editor_shader_api_resources)
ludus_editor_add_resource_objects(ludus_editor_render_graph_resources)
ludus_editor_add_default_render_graph(ludus_editor_render_graph_resources)
ludus_editor_add_resource_objects(ludus_editor_icon_resources)
ludus_editor_add_icons(ludus_editor_icon_resources)
ludus_editor_add_resource_objects(ludus_editor_application_resources)
set(editor_brand_assets
    "${PROJECT_SOURCE_DIR}/docs/wiki/assets/ludus-icon.png"
    "${PROJECT_SOURCE_DIR}/docs/wiki/assets/ludus-mark.png"
    "${PROJECT_SOURCE_DIR}/docs/wiki/assets/small/ludus-icon-16.png"
    "${PROJECT_SOURCE_DIR}/docs/wiki/assets/small/ludus-icon-24.png"
    "${PROJECT_SOURCE_DIR}/docs/wiki/assets/small/ludus-icon-32.png")
qt_add_resources(ludus_editor_application_resources ludus_brand
    PREFIX "/ludus"
    BASE "${PROJECT_SOURCE_DIR}/docs/wiki/assets"
    FILES ${editor_brand_assets})
# The startup theme the native editor plays on launch (docs/development/editor-workspace.md#startup-sound).
qt_add_resources(ludus_editor_application_resources ludus_startup_sound
    PREFIX "/ludus"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/startup-theme.flac")
# Ship editable, self-contained examples with both presentations. Generated
# build outputs and local machine settings are never part of the sample library;
# they are excluded relative to each sample root, not the checkout path.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/EditorSampleResources.cmake")
ludus_collect_editor_sample_files(editor_sample_files "${PROJECT_SOURCE_DIR}/examples"
    cornell-box live-edit-game scripted-game editor-sdk-project)
ludus_editor_add_builtin_world(ludus_editor_application_resources)
if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
    qt_add_resources(ludus_editor_application_resources ludus_diffraction_tutorial
        PREFIX "/editor-help" BASE "${PROJECT_SOURCE_DIR}/docs/examples"
        FILES "${PROJECT_SOURCE_DIR}/docs/examples/diffraction-power.md")
endif()
qt_add_resources(ludus_editor_application_resources ludus_samples
    PREFIX "/samples" BASE "${PROJECT_SOURCE_DIR}/examples" FILES ${editor_sample_files})
# The browser editor creates projects without the Python tooling. Render the CLI's
# minimal template once, leaving only the project name and target to substitute
# (docs/development/browser-editor.md#new-projects).
set(session_template_policies)
foreach(policy create templates descriptor lockfile native toolchain)
    list(APPEND session_template_policies "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/${policy}.py")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${session_template_policies})
set(session_template_directory "${CMAKE_CURRENT_BINARY_DIR}/project-templates/minimal")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import sys; sys.path.insert(0, sys.argv[1]); from pathlib import Path; from ludus_tools.create import write_session_template; print(';'.join(write_session_template(Path(sys.argv[2]), sys.argv[3])))"
    "${PROJECT_SOURCE_DIR}/scripts/python" "${session_template_directory}" "${PROJECT_VERSION}"
    RESULT_VARIABLE session_template_status OUTPUT_VARIABLE session_template_files
    ERROR_VARIABLE session_template_error OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT session_template_status EQUAL 0)
    message(FATAL_ERROR "Cannot render the editor's new-project template: ${session_template_error}")
endif()
list(TRANSFORM session_template_files PREPEND "${session_template_directory}/")
qt_add_resources(ludus_editor_application_resources ludus_project_templates
    PREFIX "/project-templates/minimal" BASE "${session_template_directory}" FILES ${session_template_files})

# Every object library the editor application and its main test executable link.
if(NOT EMSCRIPTEN)
    target_sources(ludus_editor_application PRIVATE src/internal/localization_workflow.h src/localization_workflow.cpp)
    set(editor_localization_scripts "${PROJECT_SOURCE_DIR}/scripts/python")
    qt_add_resources(ludus_editor_application_resources ludus_localization_workflow
        PREFIX "/ludus/localization" BASE "${editor_localization_scripts}"
        FILES "${editor_localization_scripts}/localization.py"
            "${editor_localization_scripts}/localization_corpus.py"
            "${editor_localization_scripts}/localization_release.py"
            "${editor_localization_scripts}/localization_xliff.py")
endif()

set(editor_application_objects
    ludus_editor_application ludus_editor_render_graph_model ludus_editor_render_graph_canvas
    ludus_editor_render_graph_authoring ludus_editor_presentation ludus_editor_content ludus_editor_content_jobs
    ludus_editor_project_explorer ludus_editor_document_well ludus_editor_geometry_model ludus_editor_world_data)
if(TARGET ludus_editor_texture_display AND LUDUS_EDITOR_RENDER_PREVIEW)
    list(APPEND editor_application_objects ludus_editor_texture_display)
endif()
if(TARGET ludus_editor_light_transformer_setup)
    list(APPEND editor_application_objects ludus_editor_light_transformer_setup)
endif()
set(editor_application_resources
    ludus_editor_application_resources ludus_editor_render_graph_resources ludus_editor_shader_api_resources
    ludus_editor_icon_resources)
# The optional World Demo sample library, the only Editor input from apps/world_demo.
set(editor_world_demo_libraries)
if(LUDUS_EDITOR_WORLD_DEMO)
    include("${PROJECT_SOURCE_DIR}/apps/world_demo/editor/editor_plugin.cmake")
    set(editor_world_demo_libraries ludus_editor_world_demo ludus_editor_world_demo_resources)
endif()

if(NOT EMSCRIPTEN)
    set(LUDUS_EDITOR_INCIDENT_INTAKE_URL "" CACHE STRING "Approved private HTTPS endpoint for Editor problem reports")
    if(NOT LUDUS_EDITOR_INCIDENT_INTAKE_URL STREQUAL "" AND
        (NOT LUDUS_EDITOR_INCIDENT_INTAKE_URL MATCHES "^https://[^/?#@ \t\r\n]+(/[^?# \t\r\n]*)?$" OR
         LUDUS_EDITOR_INCIDENT_INTAKE_URL MATCHES "[)]ludus"))
        message(FATAL_ERROR "LUDUS_EDITOR_INCIDENT_INTAKE_URL must be an HTTPS endpoint without credentials, query or fragment")
    endif()
    set(editor_source_modified false)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" status --porcelain --untracked-files=normal
        OUTPUT_VARIABLE editor_source_status ERROR_QUIET)
    if(editor_source_status)
        set(editor_source_modified true)
    endif()
    set(editor_incident_config_directory "${CMAKE_CURRENT_BINARY_DIR}/incident-config")
    configure_file(src/internal/editor_incident_config.h.in
        "${editor_incident_config_directory}/ludus_editor_incident_config.h" @ONLY)
    add_library(ludus_editor_problem_report STATIC src/problem_report_dialog.cpp src/internal/problem_report_dialog.h)
    target_include_directories(ludus_editor_problem_report PRIVATE src "${editor_incident_config_directory}")
    target_compile_definitions(ludus_editor_problem_report PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_editor_problem_report PRIVATE Qt6::Widgets Qt6::Network ludus_editor_core
        ludus_editor_crash_diagnostics ludus_editor_file_write)
    ludus_apply_project_defaults(ludus_editor_problem_report)
    list(APPEND editor_application_objects ludus_editor_problem_report)
endif()
# Finds, reads and saves the biome sources of a project, for the biome tools and for ambience zones.
add_library(ludus_editor_biome_files STATIC src/internal/biome_files.h src/biome_files.cpp)
target_include_directories(ludus_editor_biome_files PRIVATE src)
target_compile_definitions(ludus_editor_biome_files PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_biome_files PUBLIC Qt6::Core Ludus::FoundationContainers PRIVATE Ludus::ProceduralBiome)
ludus_apply_project_defaults(ludus_editor_biome_files)
target_link_libraries(ludus_editor_application PRIVATE ludus_editor_biome_files)
# Tools > Biome Definitions and Tools > Wildlife Habitat: biome (EG1) and habitat (WB08) sources checked, planned and
# saved by Ludus::ProceduralBiome.
if(NOT EMSCRIPTEN)
    ludus_editor_add_objects(ludus_editor_ui_settings src/internal/ui_workflow.h src/ui_workflow.cpp
        "${PROJECT_SOURCE_DIR}/examples/ui-settings/panel.cpp")
    target_include_directories(ludus_editor_ui_settings PRIVATE "${PROJECT_SOURCE_DIR}/examples/ui-settings")
    target_link_libraries(ludus_editor_ui_settings PUBLIC Qt6::Widgets Ludus::UiAuthoring Ludus::FoundationMath)
    list(APPEND editor_application_objects ludus_editor_ui_settings)
    ludus_editor_add_objects(ludus_editor_biome
        src/internal/biome_workflow.h src/biome_workflow.cpp
        src/internal/environment_graph_document.h src/environment_graph_document.cpp
        src/internal/environment_graph.h src/environment_graph.cpp
        src/internal/habitat_planning.h src/habitat_planning.cpp
        src/internal/habitat_report.h src/habitat_report.cpp
        src/internal/habitat_map_view.h src/habitat_map_view.cpp
        src/internal/habitat_workflow.h src/habitat_workflow.cpp)
    target_link_libraries(ludus_editor_biome PUBLIC Qt6::Widgets Ludus::ProceduralBiome Ludus::FoundationContainers
        Ludus::FoundationMath Ludus::FoundationParsingJson ludus_editor_biome_files)
    list(APPEND editor_application_objects ludus_editor_biome)
    target_sources(ludus_editor_application PRIVATE src/main_window_habitat.cpp)
    target_link_libraries(ludus_editor_application PUBLIC Ludus::ProceduralBiome)
    # Tools > Environment Packs: LA4 packs resolved and installed by Ludus::EnvironmentPack.
    ludus_editor_add_objects(ludus_editor_environment_packs
        src/internal/environment_pack_workflow.h src/environment_pack_workflow.cpp
        src/internal/environment_preset_dialog.h src/environment_preset_dialog.cpp
        src/internal/kit_assembly.h src/kit_assembly.cpp)
    target_link_libraries(ludus_editor_environment_packs PUBLIC Qt6::Widgets Ludus::EnvironmentPack
        Ludus::FoundationContainers)
    list(APPEND editor_application_objects ludus_editor_environment_packs)
    target_sources(ludus_editor_application PRIVATE src/world_kit_assembly.cpp)
    # The Logic window (RV4): project C++ render callbacks, built by the tools and run in their own worker process.
    ludus_editor_add_objects(ludus_editor_render_callbacks
        src/internal/render_callback_generation.h src/render_callback_generation.cpp
        src/internal/render_callback_worker.h src/render_callback_worker.cpp
        src/internal/render_callback_preview.h src/render_callback_preview.cpp
        src/internal/render_callback_dialogs.h src/render_callback_dialogs.cpp
        src/internal/render_callback_panel.h src/render_callback_panel.cpp)
    target_link_libraries(ludus_editor_render_callbacks PUBLIC Qt6::Widgets Ludus::RenderCallbacks
        ludus_editor_render_graph_canvas ludus_editor_presentation ludus_editor_core ludus_editor_code)
    list(APPEND editor_application_objects ludus_editor_render_callbacks)
    target_sources(ludus_editor_application PRIVATE src/main_window_render_callbacks.cpp)
    target_link_libraries(ludus_editor_application PUBLIC Ludus::RenderCallbacks)
endif()

if(TARGET character_demo_simulation)
    add_library(ludus_editor_animation STATIC src/animation_workflow.cpp src/animation_preview.cpp)
    target_include_directories(ludus_editor_animation PRIVATE src)
    target_compile_definitions(ludus_editor_animation PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_editor_animation PUBLIC Qt6::Widgets character_demo_simulation)
    find_package(Qt6 6.4 QUIET COMPONENTS OpenGLWidgets)
    if(TARGET Qt6::OpenGLWidgets)
        target_link_libraries(ludus_editor_animation PRIVATE Qt6::OpenGLWidgets)
    endif()
    ludus_apply_project_defaults(ludus_editor_animation)
    target_link_libraries(ludus_editor_application PUBLIC ludus_editor_animation)
endif()

qt_add_executable(ludus_editor main.cpp src/main_window.cpp)
# Project Luau runs in this process, never in the Editor: a stuck or crashing callback ends only its own worker.
if(LUDUS_BUILD_RENDER_SCRIPTS AND NOT EMSCRIPTEN)
    qt_add_executable(ludus_render_script_worker src/render_script_worker_main.cpp)
    target_compile_features(ludus_render_script_worker PRIVATE cxx_std_23)
    target_link_libraries(ludus_render_script_worker PRIVATE Qt6::Core Ludus::RenderScripts)
    set_target_properties(ludus_render_script_worker PROPERTIES
        WIN32_EXECUTABLE OFF
        MACOSX_BUNDLE OFF
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:ludus_editor>")
    ludus_apply_project_defaults(ludus_render_script_worker)
    add_dependencies(ludus_editor ludus_render_script_worker)
endif()
# This opt-in reference viewer is private to native qualification builds.
# Keep Metal compiler tools out of ordinary Editor builds and SDK exports.
option(LUDUS_EDITOR_MOBILE_PREVIEW "Preview the M5 route pack in the native macOS Editor" OFF)
if(LUDUS_EDITOR_MOBILE_PREVIEW)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR NOT TARGET ludus_mobile_play)
        message(FATAL_ERROR "For the mobile route preview, use a macOS Editor preset with LUDUS_BUILD_TESTS=ON.")
    endif()
    set(route_shader "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src/mobile/shaders")
    set(route_library "${CMAKE_CURRENT_BINARY_DIR}/mobile-preview.metallib")
    add_custom_command(OUTPUT "${route_library}"
        COMMAND xcrun --sdk macosx metal -c "${route_shader}/play.metal" -o mobile-preview.air
        COMMAND xcrun --sdk macosx metallib mobile-preview.air -o "${route_library}"
        DEPENDS "${route_shader}/play.metal" "${route_shader}/play_layout.h"
        VERBATIM)
    add_library(ludus_editor_mobile_preview STATIC src/mobile_preview.mm "${route_library}")
    set_target_properties(ludus_editor_mobile_preview PROPERTIES
        OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
    target_compile_definitions(ludus_editor_mobile_preview PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        LUDUS_ROUTE_LIBRARY="${route_library}")
    target_compile_options(ludus_editor_mobile_preview PRIVATE -fobjc-arc -fno-objc-exceptions)
    target_link_libraries(ludus_editor_mobile_preview PRIVATE Qt6::Widgets ludus_mobile_play
        "-framework Foundation" "-framework Metal")
    ludus_apply_project_defaults(ludus_editor_mobile_preview)
    add_dependencies(ludus_editor_mobile_preview ludus_mobile_play_pack)
    target_compile_definitions(ludus_editor PRIVATE LUDUS_EDITOR_MOBILE_PREVIEW=1)
    target_link_libraries(ludus_editor PRIVATE ludus_editor_mobile_preview)

    add_executable(ludus_mobile_preview_check tests/mobile_preview.cpp)
    target_link_libraries(ludus_mobile_preview_check PRIVATE Qt6::Widgets ludus_editor_mobile_preview)
    target_compile_definitions(ludus_mobile_preview_check PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        LUDUS_ROUTE_DIRECTORY="${PROJECT_BINARY_DIR}/apps/mobile/assets")
    ludus_apply_project_defaults(ludus_mobile_preview_check)
    add_test(NAME ludus_editor_mobile_preview COMMAND ludus_mobile_preview_check)
    set_tests_properties(ludus_editor_mobile_preview PROPERTIES LABELS "mobile;editor;gpu")
endif()
if(NOT EMSCRIPTEN)
    target_sources(ludus_editor PRIVATE src/startup_profile.cpp)
    target_link_libraries(ludus_editor PRIVATE Ludus::FoundationContainers Ludus::FoundationProfiling)
endif()
if(TARGET ludus_first_person_player)
    add_dependencies(ludus_editor ludus_first_person_player)
    # Stage beside the native editor executable, including inside its macOS bundle.
    set_target_properties(ludus_first_person_player PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ludus_editor.app/Contents/MacOS")
endif()
if(WIN32 AND LUDUS_EDITOR_RENDER_PREVIEW)
    ludus_attach_d3d12_agility(ludus_editor "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
        "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
endif()
# The application object library owns main_window.h and its meta-object.
# The executable has no additional Qt meta-objects. Scanning it would wait
# for all the linked objects before even starting main_window.cpp.
set_target_properties(ludus_editor PROPERTIES AUTOMOC OFF)
if(APPLE)
    target_link_libraries(ludus_editor PRIVATE "-framework AppKit" "-framework CoreGraphics")
    target_sources(ludus_editor PRIVATE resources/ludus.icns)
    set_source_files_properties(resources/ludus.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(ludus_editor PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/EditorInfo.plist.in"
        MACOSX_BUNDLE_GUI_IDENTIFIER "org.ludus.editor"
        MACOSX_BUNDLE_BUNDLE_NAME "Ludus Editor"
        MACOSX_BUNDLE_ICON_FILE "ludus.icns")
endif()
target_include_directories(ludus_editor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ludus_editor PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor PRIVATE ${editor_application_objects} ${editor_application_resources}
    ${editor_world_demo_libraries})
if(LUDUS_EDITOR_WORLD_DEMO)
    target_compile_definitions(ludus_editor PRIVATE LUDUS_EDITOR_WORLD_DEMO=1)
endif()
ludus_apply_project_defaults(ludus_editor)
if(LUDUS_EDITOR_CRASH_CAPTURE)
    # dSYM is produced from this exact linked executable, before any later stripping/signing.
    find_program(editor_dsymutil NAMES llvm-dsymutil dsymutil REQUIRED)
    # Link the compile units in parallel when this dsymutil offers the
    # parallel DWARF linker. Older Xcode versions retain their default.
    execute_process(COMMAND "${editor_dsymutil}" --help OUTPUT_VARIABLE editor_dsymutil_help)
    set(editor_dsymutil_options)
    if(editor_dsymutil_help MATCHES "--linker ")
        list(APPEND editor_dsymutil_options --linker parallel)
    endif()
    foreach(target IN ITEMS ludus_editor ${editor_application_objects})
        target_compile_options(${target} PRIVATE -g)
    endforeach()
    add_custom_command(TARGET ludus_editor POST_BUILD
        COMMAND "${editor_dsymutil}" ${editor_dsymutil_options}
            "$<TARGET_FILE:ludus_editor>" -o "$<TARGET_BUNDLE_DIR:ludus_editor>.dSYM"
        VERBATIM)
    ludus_editor_bundle_crash_capture(ludus_editor)
    target_compile_definitions(ludus_editor PRIVATE LUDUS_EDITOR_CRASH_CAPTURE=1)
    target_link_libraries(ludus_editor PRIVATE Ludus::FoundationContainers)
    set(editor_default_sentry_dsn "${LUDUS_EDITOR_SENTRY_DSN}")
    set(editor_has_team_sentry_default false)
    if(editor_default_sentry_dsn STREQUAL "team")
        set(editor_default_sentry_dsn "${editor_team_sentry_dsn}")
        set(editor_has_team_sentry_default true)
    endif()
    if(editor_default_sentry_dsn MATCHES "[\"\n\r]" OR editor_default_sentry_dsn MATCHES "\\)ludus")
        message(FATAL_ERROR "LUDUS_EDITOR_SENTRY_DSN must be team, empty, or a single-line project DSN")
    endif()
    set(editor_crash_config_directory "${CMAKE_CURRENT_BINARY_DIR}/crash-config")
    file(MAKE_DIRECTORY "${editor_crash_config_directory}")
    configure_file(src/internal/crash_config.h.in
        "${editor_crash_config_directory}/ludus_editor_crash_config.h" @ONLY)
    target_include_directories(ludus_editor PRIVATE "${editor_crash_config_directory}" "${editor_incident_config_directory}")
    # The application and the crash probe link one compiled crash-reporting front end.
    ludus_editor_add_objects(ludus_editor_crash_reporting src/internal/crash_reporting.h src/crash_reporting.cpp)
    target_include_directories(ludus_editor_crash_reporting PRIVATE "${editor_crash_config_directory}" "${editor_incident_config_directory}")
    target_link_libraries(ludus_editor_crash_reporting PUBLIC Qt6::Widgets Ludus::FoundationContainers
        ludus_editor_crash_capture ludus_editor_crash_diagnostics Ludus::FoundationLogging Ludus::FoundationTime)
    target_compile_options(ludus_editor_crash_reporting PRIVATE -g)
    target_link_libraries(ludus_editor PRIVATE ludus_editor_crash_reporting)
    # Small production-path crash probe; enabled independently of the full Catch2 test graph.
    option(LUDUS_EDITOR_CRASH_CAPTURE_TESTS "Build the native crash-capture subprocess probe" OFF)
    if(LUDUS_EDITOR_CRASH_CAPTURE_TESTS)
        add_executable(ludus_editor_crash_probe tests/crash_capture_probe.cpp)
        target_include_directories(ludus_editor_crash_probe PRIVATE src "${editor_crash_config_directory}" "${editor_incident_config_directory}")
        target_compile_definitions(ludus_editor_crash_probe PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_editor_crash_probe PRIVATE ludus_editor_crash_reporting Qt6::Widgets
            Ludus::FoundationContainers)
        ludus_apply_project_defaults(ludus_editor_crash_probe)
        ludus_editor_bundle_crash_capture(ludus_editor_crash_probe)
        add_test(NAME ludus_editor_crash_capture
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_crash_capture.py"
                "$<TARGET_FILE:ludus_editor_crash_probe>" "$<TARGET_FILE:ludus_crash_handler>")
        set_tests_properties(ludus_editor_crash_capture PROPERTIES LABELS "editor;crash;native" TIMEOUT 180)
    endif()
endif()

# The editor is a developer tool, never part of the installed SDK: no install()
# rule and no LudusTargets export entry here, by design (E01).
if(APPLE)
    target_link_libraries(ludus_editor PRIVATE ludus_editor_accessibility)
endif()

# --- Offscreen logic/widget tests --------------------------------------------
# Offscreen Qt tests verify logic and widget wiring without a GPU/compositor.
# They do NOT prove native Wayland interaction or that a game rendered a frame.
if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    # Use native Windows widget metrics. Widget/logic suites do not submit GPU
    # frames; the dedicated native journeys below exercise WARP presentation.
    set(editor_test_environment "QT_QPA_PLATFORM=offscreen")
    # The suite's wall time is mostly waiting (fixture servers, restart backoff),
    # and hosted macOS runs it about 1.6 times slower than a local M-series Mac.
    # Hosted macOS exceeded 60 s on 2026-11-24 and took 90 to 100 s of the next
    # limit, 120 s, on 2026-12-28 (108 s with ASan). Hosted Windows took 84 s.
    # On macOS ASan it then took 125 to 149 s in five runs up to 2026-12-30.
    # Individual performance assertions still enforce their own limits.
    set(code_editor_timeout 240)
    if(WIN32)
        set(editor_test_environment "QT_QPA_PLATFORM=windows;QSG_RHI_PREFER_SOFTWARE_RENDERER=1;LUDUS_EDITOR_VIEWPORT=disabled")
    endif()
    # Render-graph builds lower the forward profile's LUSL recipes. The substitute SDKs of these tests copy the
    # shader helpers without bin/luslc, so name this tree's luslc (render_graph_language.find_luslc).
    if(TARGET luslc)
        list(APPEND editor_test_environment "LUDUS_LUSLC=$<TARGET_FILE:luslc>")
    endif()
    # The in-process LUSL contexts are compared with the Buffer records this compiler reflects.
    if(LUDUS_SLANG_COMPILER)
        list(APPEND editor_test_environment "LUDUS_TEST_SLANG=${LUDUS_SLANG_COMPILER}")
    endif()
    if(LUDUS_BUILD_RENDER_SCRIPTS)
        list(APPEND editor_test_environment
            "LUDUS_RENDER_SCRIPT_WORKER=$<TARGET_FILE:ludus_render_script_worker>")
    endif()
    if(LUDUS_ENABLE_ASAN AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # LeakSanitizer cannot follow fontconfig's offset-encoded pattern elements (see the file).
        list(APPEND editor_test_environment
            "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/lsan_suppressions.txt")
    endif()
    set(content_editor_timeout 60)
    set(editor_shard_count 4)
    set(editor_shard_timeout 600)
    set(graph_configuration_shard_count 2)
    set(graph_configuration_timeout 180)
    if(LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN)
        # Hosted macOS ASan/UBSan took 158.2 s for render graph configuration shard 0
        # (88% of 180 s) in batch 45442382423.
        set(graph_configuration_timeout 300)
    endif()
    if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND LUDUS_ENABLE_ASAN)
        # With four Editor shards the slowest took 428 s on hosted macOS (batch 51922793372) and passed
        # 600 s on a slower runner (batch 51879492022): its second half alone took 455 s. On Linux it
        # took 542 s and 572 s (batches 52566244722 and 52637780392). Halve the cases per shard and
        # keep declaration order.
        set(editor_shard_count 8)
    endif()
    if(WIN32 AND LUDUS_ENABLE_ASAN)
        # The instrumented content scan took 57 seconds on the hosted runner;
        # keep the process deadlines distinct from the tests' own assertions.
        set(content_editor_timeout 120)
        # With four name-ordered Editor shards and two configuration shards, the slowest took
        # 601 s (run 51343761091) and 421 s (run 51368260109), respectively. With eight, Editor shard 1
        # took 577 s (batch 52973530094) and passed 600 s (run 53155958639) while the eight together
        # took 3,938 s. Halve the cases per shard again to leave headroom. The Windows lanes discover
        # all indices from CTest.
        set(editor_shard_count 16)
        set(graph_configuration_shard_count 4)
        set(graph_configuration_timeout 600)
    endif()
    add_executable(ludus_editor_texture_benchmark EXCLUDE_FROM_ALL
        tests/texture_display_benchmark.cpp src/texture_inspection.cpp)
    target_include_directories(ludus_editor_texture_benchmark PRIVATE src)
    target_compile_definitions(ludus_editor_texture_benchmark PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_editor_texture_benchmark PRIVATE Qt6::Gui
        Ludus::FoundationMath Ludus::FoundationProfiling)
    ludus_apply_project_defaults(ludus_editor_texture_benchmark)
    if(TARGET Qt6::Quick)
        add_executable(ludus_viewport_overlay_benchmark EXCLUDE_FROM_ALL
            tests/viewport_object_overlay_benchmark.cpp src/viewport_object_overlay_geometry.cpp)
        target_include_directories(ludus_viewport_overlay_benchmark PRIVATE src)
        target_compile_definitions(ludus_viewport_overlay_benchmark PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_viewport_overlay_benchmark PRIVATE Qt6::Widgets Qt6::Quick Qt6::Test
            Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationProfiling)
        ludus_apply_project_defaults(ludus_viewport_overlay_benchmark)
    endif()
    find_package(Catch2 3 REQUIRED)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    # One Catch2 session entry point for every editor test executable. Its
    # `--trace-output` option captures CPU scopes and viewport spans for the
    # runtime profile scenarios, so the trace libraries come with it.
    ludus_editor_add_objects(ludus_editor_test_main tests/main.cpp tests/filesystem_fixture.cpp tests/widget_fixture.cpp)
    target_compile_definitions(ludus_editor_test_main PUBLIC "LUDUS_TEST_PYTHON=\"${Python3_EXECUTABLE}\"")
    target_link_libraries(ludus_editor_test_main PUBLIC Qt6::Widgets Catch2::Catch2 Ludus::FoundationBase
        Ludus::FoundationContainers Ludus::FoundationProfiling ludus_editor_viewport_trace)
    ludus_enable_test_exceptions(ludus_editor_test_main)
    if(TARGET ludus_editor_animation)
        add_executable(ludus_animation_editor_tests tests/animation_editor_tests.cpp)
        target_include_directories(ludus_animation_editor_tests PRIVATE src)
        target_compile_definitions(ludus_animation_editor_tests PRIVATE
            "LUDUS_EDITOR_PROJECT_ROOT=\"${PROJECT_SOURCE_DIR}\"")
        target_link_libraries(ludus_animation_editor_tests PRIVATE ludus_editor_animation Qt6::Test Catch2::Catch2)
        ludus_apply_project_defaults(ludus_animation_editor_tests)
        ludus_enable_test_exceptions(ludus_animation_editor_tests)
        add_test(NAME ludus_animation_editor_tests COMMAND ludus_animation_editor_tests)
        set_tests_properties(ludus_animation_editor_tests PROPERTIES LABELS "unit;editor;animation" TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW)
        # Depth packing and its submission retry on the reference backend. Needs no GPU.
        add_executable(ludus_editor_texture_readback_tests tests/render_target_reader_tests.cpp)
        target_include_directories(ludus_editor_texture_readback_tests PRIVATE src
            "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src" "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/tests")
        target_compile_definitions(ludus_editor_texture_readback_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_editor_texture_readback_tests PRIVATE ludus_editor_texture_readback
            Ludus::GraphicsRhi ludus_rhi_reference_backend ludus_rhi_reference_device Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_editor_texture_readback_tests)
        ludus_enable_test_exceptions(ludus_editor_texture_readback_tests)
        add_test(NAME ludus_editor_texture_readback_tests COMMAND ludus_editor_texture_readback_tests)
        set_tests_properties(ludus_editor_texture_readback_tests PROPERTIES LABELS "unit;editor;renderer" TIMEOUT 60)
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
        # Outline composition and its frame retry on the reference backend. Needs no GPU.
        add_executable(ludus_editor_graph_display_tests tests/graph_display_frames_tests.cpp)
        target_include_directories(ludus_editor_graph_display_tests PRIVATE src
            "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src" "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/tests")
        target_compile_definitions(ludus_editor_graph_display_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_editor_graph_display_tests PRIVATE ludus_editor_display_frames Ludus::GraphicsRhi
            ludus_rhi_reference_backend ludus_rhi_reference_device Catch2::Catch2WithMain)
        ludus_compile_renderer_shaders(TARGET ludus_editor_graph_display_tests SHADERS renderer_composite)
        ludus_apply_project_defaults(ludus_editor_graph_display_tests)
        ludus_enable_test_exceptions(ludus_editor_graph_display_tests)
        add_test(NAME ludus_editor_graph_display_tests COMMAND ludus_editor_graph_display_tests)
        set_tests_properties(ludus_editor_graph_display_tests PROPERTIES LABELS "unit;editor;renderer" TIMEOUT 60)
    endif()
    add_executable(ludus_document_well_tests tests/document_pair_tests.cpp tests/rendering_layout_tests.cpp)
    set_target_properties(ludus_document_well_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_document_well_tests PRIVATE src)
    target_compile_definitions(ludus_document_well_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_document_well_tests PRIVATE ludus_editor_document_well Qt6::Widgets Qt6::Test
        Ludus::FoundationBase Catch2::Catch2)
    ludus_apply_project_defaults(ludus_document_well_tests)
    ludus_enable_test_exceptions(ludus_document_well_tests)
    add_test(NAME ludus_document_well_tests COMMAND ludus_document_well_tests)
    set_tests_properties(ludus_document_well_tests PROPERTIES LABELS "unit;editor;layout" TIMEOUT 30
        ENVIRONMENT "${editor_test_environment}")
    # The preview's shadow frame and viewport as two producers on the reference backend. Needs no Qt and no GPU.
    add_executable(ludus_editor_shadow_frame_tests tests/preview_shadow_frame_tests.cpp)
    target_include_directories(ludus_editor_shadow_frame_tests PRIVATE src
        "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/tests"
        "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src" "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/tests")
    target_link_libraries(ludus_editor_shadow_frame_tests PRIVATE ludus_editor_shadow_frame Ludus::GraphicsRenderer
        ludus_rhi_reference_backend ludus_rhi_reference_device Ludus::FoundationContainers Ludus::FoundationMath
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_editor_shadow_frame_tests)
    ludus_enable_test_exceptions(ludus_editor_shadow_frame_tests)
    add_test(NAME ludus_editor_shadow_frame_tests COMMAND ludus_editor_shadow_frame_tests)
    set_tests_properties(ludus_editor_shadow_frame_tests PROPERTIES LABELS "unit;editor;renderer" TIMEOUT 60)
    # Button mappings of every platform from scripted readings. Needs no controller, window or GPU.
    add_executable(ludus_editor_game_controller_tests tests/game_controller_tests.cpp)
    if(APPLE)
        target_sources(ludus_editor_game_controller_tests PRIVATE tests/game_controller_macos_tests.mm)
    endif()
    target_include_directories(ludus_editor_game_controller_tests PRIVATE src)
    target_link_libraries(ludus_editor_game_controller_tests PRIVATE ludus_editor_game_controller
        Ludus::FoundationContainers Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_editor_game_controller_tests)
    ludus_enable_test_exceptions(ludus_editor_game_controller_tests)
    add_test(NAME ludus_editor_game_controller_tests COMMAND ludus_editor_game_controller_tests)
    set_tests_properties(ludus_editor_game_controller_tests PROPERTIES LABELS "unit;editor" TIMEOUT 30)
    # Launches the real editor: an invalid command line or --help returns from main.
    add_test(NAME ludus_editor_command_line_exit
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_command_line_exit.py"
            "$<TARGET_FILE:ludus_editor>")
    set_tests_properties(ludus_editor_command_line_exit PROPERTIES LABELS "editor" TIMEOUT 120)
    if(APPLE)
        # Native Cocoa checks: the accessibility bridge and the colour space windows declare.
        add_executable(ludus_editor_accessibility_tests tests/accessibility_tests.mm
            tests/display_colour_space_tests.mm)
        target_include_directories(ludus_editor_accessibility_tests PRIVATE src)
        target_compile_definitions(ludus_editor_accessibility_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_editor_accessibility_tests PRIVATE ludus_editor_accessibility Qt6::Widgets Qt6::Test Catch2::Catch2
            Ludus::FoundationBase "-framework AppKit" "-framework QuartzCore")
        ludus_apply_project_defaults(ludus_editor_accessibility_tests)
        ludus_enable_test_exceptions(ludus_editor_accessibility_tests)
        add_test(NAME ludus_editor_accessibility_tests COMMAND ludus_editor_accessibility_tests)
        set_tests_properties(ludus_editor_accessibility_tests PROPERTIES LABELS "unit;editor;native;accessibility"
            TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=cocoa")
    endif()
    add_executable(ludus_code_editor_tests tests/code_editor_tests.cpp tests/code_document_tests.cpp tests/code_navigation_tests.cpp tests/code_language_registry_tests.cpp tests/code_latency_probe_tests.cpp tests/code_file_document_tests.cpp tests/code_edit_set_tests.cpp tests/code_document_registry_tests.cpp tests/code_recovery_journal_tests.cpp tests/code_editor_area_tests.cpp tests/code_status_bar_tests.cpp tests/script_code_document_tests.cpp tests/code_multi_cursor_tests.cpp tests/code_find_overlay_tests.cpp tests/code_search_tests.cpp tests/code_pairs_tests.cpp tests/code_keymap_tests.cpp tests/code_syntax_runtime_tests.cpp tests/code_syntax_grammar_tests.cpp tests/code_syntax_service_tests.cpp tests/language_client_tests.cpp tests/native_code_workspace_tests.cpp tests/code_semantic_layers_tests.cpp tests/code_references_window_tests.cpp tests/code_snippet_tests.cpp tests/code_workspace_edit_tests.cpp tests/code_completion_sources_tests.cpp tests/code_completion_ranking_tests.cpp tests/code_literal_tests.cpp tests/lusl_argument_binding_tests.cpp tests/lusl_formatting_tests.cpp tests/shader_formatting_tests.cpp tests/shader_style_tests.cpp tests/code_reference_tests.cpp tests/debug_inspection_tests.cpp tests/code_m9_tests.cpp tests/code_editor_benchmark.cpp)
    target_include_directories(ludus_code_editor_tests PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_definitions(ludus_code_editor_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    configure_file(tests/formatter_fixture.py generated/formatter_fixture.py COPYONLY)
    configure_file(tests/slang_server_fixture.py generated/slang_server_fixture.py COPYONLY)
    set_source_files_properties(tests/debug_inspection_tests.cpp PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_NATIVE_DEBUG_FIXTURE=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/native_debug_fixture.cpp\"")
    configure_file(tests/dap_server_fixture.py generated/dap_server_fixture.py COPYONLY)
    configure_file(tests/language_server_fixture.py generated/language_server_fixture.py COPYONLY)
    target_compile_definitions(ludus_code_editor_tests PRIVATE
        "LUDUS_SLANG_FIXTURE=\"${CMAKE_CURRENT_BINARY_DIR}/generated/slang_server_fixture.py\""
        "LUDUS_LANGUAGE_SERVER_FIXTURE=\"${CMAKE_CURRENT_BINARY_DIR}/generated/language_server_fixture.py\""
        "LUDUS_DAP_FIXTURE=\"${CMAKE_CURRENT_BINARY_DIR}/generated/dap_server_fixture.py\""
        "LUDUS_TEST_PYTHON=\"${Python3_EXECUTABLE}\"")
    # The LUSL signature help case serves the SDK scene header and the math header it includes.
    target_compile_definitions(ludus_code_editor_tests PRIVATE
        "LUDUS_SCENE_SHADER_HEADER=\"${PROJECT_SOURCE_DIR}/modules/graphics/renderer/shaders/scene_shader.luslh\""
        "LUDUS_MATH_SHADER_HEADER=\"${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/foundation_math.luslh\"")
    target_compile_definitions(ludus_code_editor_tests PRIVATE
        "LUDUS_FORMATTER_FIXTURE=\"${CMAKE_CURRENT_BINARY_DIR}/generated/formatter_fixture.py\""
        "LUDUS_TEST_TOOLING_ROOT=\"${PROJECT_SOURCE_DIR}\"")
    target_compile_definitions(ludus_code_editor_tests PRIVATE
        "LUDUS_TEST_CMAKE=\"${CMAKE_COMMAND}\""
        "LUDUS_TEST_NINJA=\"${CMAKE_MAKE_PROGRAM}\""
        "LUDUS_TEST_CXX=\"${CMAKE_CXX_COMPILER}\""
        "LUDUS_TEST_SYSROOT=\"${CMAKE_OSX_SYSROOT}\"")
    target_link_libraries(ludus_code_editor_tests PRIVATE ludus_editor_code Qt6::Test
        Ludus::FoundationBase Ludus::ShaderLanguage Catch2::Catch2 ludus_editor_tree_sitter)
    ludus_apply_project_defaults(ludus_code_editor_tests)
    ludus_enable_test_exceptions(ludus_code_editor_tests)
    # The LUSL code action case starts this tree's `luslc lsp` through LUDUS_LUSLC.
    if(TARGET luslc)
        add_dependencies(ludus_code_editor_tests luslc)
    endif()
    add_test(NAME ludus_code_editor_tests COMMAND ludus_code_editor_tests)
    # Linear-work and search cases assert wall-clock ceilings; keep them off a
    # runner shared with parallel CTest GPU cases.
    set_tests_properties(ludus_code_editor_tests PROPERTIES LABELS "unit;editor;text" TIMEOUT "${code_editor_timeout}"
        ENVIRONMENT "${editor_test_environment}" RUN_SERIAL TRUE)
    # Replay the content suite through the browser's single-owner scheduler as
    # well as the normal native worker. No Qt/Wasm-private APIs enter this target.
    add_executable(ludus_editor_browser_content_tests tests/content_browser_tests.cpp src/content_jobs.cpp)
    set_target_properties(ludus_editor_browser_content_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_editor_browser_content_tests PRIVATE src
        "${PROJECT_SOURCE_DIR}/modules/audio/tests")
    target_compile_definitions(ludus_editor_browser_content_tests PRIVATE
        QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII LUDUS_EDITOR_COOPERATIVE_CONTENT_JOBS=1)
    target_link_libraries(ludus_editor_browser_content_tests PRIVATE ludus_editor_content ludus_editor_presentation
        ludus_editor_icon_resources Qt6::Core Qt6::Widgets Qt6::Test Ludus::AudioContent Ludus::FoundationMath ludus_stb_image Catch2::Catch2)
    ludus_apply_project_defaults(ludus_editor_browser_content_tests)
    ludus_enable_test_exceptions(ludus_editor_browser_content_tests)
    add_test(NAME ludus_editor_browser_content_tests COMMAND ludus_editor_browser_content_tests)
    set_tests_properties(ludus_editor_browser_content_tests PROPERTIES
        LABELS "unit;editor;browser" TIMEOUT "${content_editor_timeout}" ENVIRONMENT "${editor_test_environment}")
    if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(TARGET ludus_content_validate)
            add_executable(ludus_editor_vorbis_fixture tests/vorbis_fixture.cpp)
            target_include_directories(ludus_editor_vorbis_fixture PRIVATE src)
            target_compile_definitions(ludus_editor_vorbis_fixture PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
            target_link_libraries(ludus_editor_vorbis_fixture PRIVATE ludus_editor_content
                ludus_editor_content_jobs ludus_editor_presentation ludus_editor_icon_resources)
            ludus_apply_project_defaults(ludus_editor_vorbis_fixture)
            add_dependencies(ludus_editor_vorbis_fixture ludus_content_validate)
            add_test(NAME ludus_editor_vorbis_package COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_vorbis_package.py"
                "$<TARGET_FILE:ludus_editor_vorbis_fixture>" "$<TARGET_FILE:ludus_content_validate>")
            set_tests_properties(ludus_editor_vorbis_package PROPERTIES
                LABELS "editor;audio;packaging" TIMEOUT 90 SKIP_RETURN_CODE 77)
        endif()
        add_executable(ludus_editor_cooked_content_recovery_tests tests/cooked_content_recovery_tests.cpp)
        set_target_properties(ludus_editor_cooked_content_recovery_tests PROPERTIES AUTOMOC ON)
        target_include_directories(ludus_editor_cooked_content_recovery_tests PRIVATE src)
        target_compile_definitions(ludus_editor_cooked_content_recovery_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_editor_cooked_content_recovery_tests PRIVATE ludus_editor_content
            ludus_editor_content_jobs ludus_editor_presentation ludus_editor_icon_resources ludus_editor_test_main Qt6::Test)
        ludus_apply_project_defaults(ludus_editor_cooked_content_recovery_tests)
        ludus_enable_test_exceptions(ludus_editor_cooked_content_recovery_tests)
        add_test(NAME ludus_editor_cooked_content_recovery_tests COMMAND ludus_editor_cooked_content_recovery_tests)
        set_tests_properties(ludus_editor_cooked_content_recovery_tests PROPERTIES
            LABELS "unit;editor;native" TIMEOUT 20 ENVIRONMENT "${editor_test_environment}")
    endif()
    if(TARGET ludus_editor_ui_settings)
        add_executable(ludus_editor_ui_settings_tests tests/ui_workflow_tests.cpp)
        target_include_directories(ludus_editor_ui_settings_tests PRIVATE src)
        target_compile_definitions(ludus_editor_ui_settings_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
            LUDUS_SETTINGS_FIXTURE="${PROJECT_SOURCE_DIR}/examples/ui-settings/settings.ui.json")
        target_link_libraries(ludus_editor_ui_settings_tests PRIVATE ludus_editor_ui_settings ludus_editor_test_main Qt6::Test)
        ludus_apply_project_defaults(ludus_editor_ui_settings_tests)
        ludus_enable_test_exceptions(ludus_editor_ui_settings_tests)
        add_test(NAME ludus_editor_ui_settings_tests COMMAND ludus_editor_ui_settings_tests)
        set_tests_properties(ludus_editor_ui_settings_tests PROPERTIES LABELS "unit;editor" TIMEOUT 60
            ENVIRONMENT "${editor_test_environment}")
    endif()
    if(TARGET ludus_editor_biome)
        add_executable(ludus_editor_biome_tests tests/biome_workflow_tests.cpp tests/habitat_workflow_tests.cpp
            tests/environment_graph_tests.cpp)
        target_include_directories(ludus_editor_biome_tests PRIVATE src)
        target_compile_definitions(ludus_editor_biome_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
            LUDUS_BIOME_FIXTURES_DIR="${PROJECT_SOURCE_DIR}/modules/content/procedural/biome/tests/data")
        target_link_libraries(ludus_editor_biome_tests PRIVATE ludus_editor_biome ludus_editor_test_main Qt6::Test)
        ludus_apply_project_defaults(ludus_editor_biome_tests)
        ludus_enable_test_exceptions(ludus_editor_biome_tests)
        add_test(NAME ludus_editor_biome_tests COMMAND ludus_editor_biome_tests)
        set_tests_properties(ludus_editor_biome_tests PROPERTIES LABELS "unit;editor" TIMEOUT 60
            ENVIRONMENT "${editor_test_environment}")
    endif()
    if(TARGET ludus_editor_environment_packs)
        add_executable(ludus_editor_environment_pack_tests tests/environment_pack_workflow_tests.cpp)
        target_include_directories(ludus_editor_environment_pack_tests PRIVATE src)
        target_compile_definitions(ludus_editor_environment_pack_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
            LUDUS_ENVIRONMENT_PACKS_DIR="${PROJECT_SOURCE_DIR}/modules/content/environment_pack/packs")
        target_link_libraries(ludus_editor_environment_pack_tests PRIVATE
            ludus_editor_environment_packs ludus_editor_test_main Qt6::Test)
        ludus_apply_project_defaults(ludus_editor_environment_pack_tests)
        ludus_enable_test_exceptions(ludus_editor_environment_pack_tests)
        add_test(NAME ludus_editor_environment_pack_tests COMMAND ludus_editor_environment_pack_tests)
        set_tests_properties(ludus_editor_environment_pack_tests PROPERTIES LABELS "unit;editor" TIMEOUT 60
            ENVIRONMENT "${editor_test_environment}")
    endif()
    if(TARGET ludus_editor_render_callbacks AND TARGET ludus_render_callbacks_fixture_worker)
        add_executable(ludus_editor_render_callback_tests tests/render_callback_tests.cpp
            tests/world_data_worker_tests.cpp)
        set_target_properties(ludus_editor_render_callback_tests PROPERTIES AUTOMOC ON)
        target_include_directories(ludus_editor_render_callback_tests PRIVATE src)
        get_target_property(callback_fixture ludus_render_callbacks BINARY_DIR)
        target_compile_definitions(ludus_editor_render_callback_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
            LUDUS_SOURCE_DIR="${PROJECT_SOURCE_DIR}" LUDUS_CALLBACK_FIXTURE_DIR="${callback_fixture}/fixture"
            LUDUS_DISTANCE_WORKER="$<TARGET_FILE:ludus_world_distance_worker>"
            LUDUS_CALLBACK_FIXTURE_WORKER="$<TARGET_FILE:ludus_render_callbacks_fixture_worker>"
            LUDUS_CALLBACK_FIXTURE_REPLAY="$<TARGET_FILE:ludus_render_callbacks_fixture_replay>")
        # Objects do not propagate through an object library, so the executable names the ones the panel uses.
        target_link_libraries(ludus_editor_render_callback_tests PRIVATE ludus_editor_render_callbacks
            ludus_world_distance_schema ludus_world_data_shared_tests
            ludus_editor_render_graph_canvas ludus_editor_render_graph_model ludus_editor_presentation
            ludus_editor_icon_resources ludus_editor_test_main Qt6::Test)
        add_dependencies(ludus_editor_render_callback_tests ludus_render_callbacks_fixture_worker ludus_world_distance_worker
            ludus_render_callbacks_fixture_replay)
        ludus_apply_project_defaults(ludus_editor_render_callback_tests)
        ludus_enable_test_exceptions(ludus_editor_render_callback_tests)
        add_test(NAME ludus_editor_render_callback_tests COMMAND ludus_editor_render_callback_tests)
        set_tests_properties(ludus_editor_render_callback_tests PROPERTIES LABELS "unit;editor" TIMEOUT 120
            ENVIRONMENT "${editor_test_environment}")
    endif()
    add_executable(ludus_project_explorer_tests tests/project_explorer_tests.cpp)
    set_target_properties(ludus_project_explorer_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_project_explorer_tests PRIVATE src)
    target_compile_definitions(ludus_project_explorer_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_project_explorer_tests PRIVATE ludus_editor_project_explorer ludus_editor_presentation
        ludus_editor_icon_resources Qt6::Widgets Qt6::Test Ludus::FoundationBase Catch2::Catch2)
    ludus_apply_project_defaults(ludus_project_explorer_tests)
    ludus_enable_test_exceptions(ludus_project_explorer_tests)
    add_test(NAME ludus_project_explorer_tests COMMAND ludus_project_explorer_tests)
    set_tests_properties(ludus_project_explorer_tests PROPERTIES LABELS "unit;editor" TIMEOUT 30
        ENVIRONMENT "${editor_test_environment}")
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
        add_executable(ludus_light_transformer_preview_setup_tests tests/light_transformer_preview_setup_tests.cpp)
        target_include_directories(ludus_light_transformer_preview_setup_tests PRIVATE src)
        target_compile_definitions(ludus_light_transformer_preview_setup_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
        target_link_libraries(ludus_light_transformer_preview_setup_tests PRIVATE ludus_editor_light_transformer_setup
            Qt6::Core Ludus::GraphicsRenderer Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_light_transformer_preview_setup_tests)
        ludus_enable_test_exceptions(ludus_light_transformer_preview_setup_tests)
        add_test(NAME ludus_light_transformer_preview_setup_tests COMMAND ludus_light_transformer_preview_setup_tests)
        set_tests_properties(ludus_light_transformer_preview_setup_tests PROPERTIES LABELS "unit;editor;light-transformer" TIMEOUT 60)
    endif()
    if(NOT EMSCRIPTEN)
        add_test(NAME ludus_editor_copernicus
            COMMAND "${Python3_EXECUTABLE}" -I -S -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_copernicus.py")
        set_tests_properties(ludus_editor_copernicus PROPERTIES LABELS "unit;editor;terrain" TIMEOUT 30)
    endif()
    add_executable(ludus_editor_tests
        tests/profiling_tests.cpp
        tests/gpu_recording_tests.cpp
        tests/graphics_capture_tests.cpp
        tests/viewport_trace_tests.cpp
        tests/import_report_tests.cpp
        tests/world_import_plan_tests.cpp
        tests/playable_world_tests.cpp
        tests/device_world_capture_tests.cpp
        tests/play_on_device_tests.cpp
        tests/world_ambience_picker_tests.cpp
        tests/world_ambience_zones_tests.cpp
        tests/world_sequence_timeline_tests.cpp
        tests/world_workspace_tests.cpp
        tests/world_lighting_scene_tests.cpp
        tests/world_terrain_tests.cpp
        tests/world_terrain_layers_tests.cpp
        tests/world_coverage_tests.cpp
        tests/world_terrain_cook_tests.cpp
        tests/terrain_probe_tests.cpp
        tests/world_human_tests.cpp
        tests/world_foliage_tests.cpp
        tests/world_biome_dressing_tests.cpp
        tests/world_foliage_workspace_tests.cpp
        tests/world_terrain_stroke_tests.cpp
        tests/world_settlements_tests.cpp
        tests/world_terrain_routes_tests.cpp
        tests/world_terrain_waterways_tests.cpp
        tests/world_terrain_landforms_tests.cpp
        tests/world_aperture_tests.cpp
        tests/graph_bindings_tests.cpp
        tests/wave_power_tests.cpp
        tests/world_virtual_detector_tests.cpp
        tests/world_diffraction_worlds_tests.cpp
        tests/world_absorbing_medium_tests.cpp
        tests/world_analytic_surface_tests.cpp
        tests/world_renderable_material_tests.cpp
        tests/world_bindings_tests.cpp
        tests/material_inspection_tests.cpp
        tests/material_isolated_preview_tests.cpp
        tests/inspector_fields_tests.cpp
        tests/world_render_variables_tests.cpp
        tests/level_workspace_tests.cpp
        tests/render_authoring_tests.cpp
        tests/world_lighting_switch_tests.cpp
        tests/world_light_switch_tests.cpp
        tests/world_visibility_tests.cpp
        tests/world_cells_tests.cpp
        tests/world_climate_tests.cpp
        tests/world_climate_generation_tests.cpp
        tests/world_environment_tests.cpp
        tests/world_environment_comparison_tests.cpp
        tests/world_properties_layout_tests.cpp
        tests/world_property_transactions_tests.cpp
        tests/world_names_layout_tests.cpp
        tests/world_hierarchy_tests.cpp
        tests/world_camera_tests.cpp
        tests/camera_composition_tests.cpp
        tests/world_start_view_tests.cpp
        tests/viewport_debug_tests.cpp
        tests/tooltip_text_tests.cpp
        tests/preview_generation_tests.cpp
        tests/viewport_navigation_tests.cpp
        tests/orbit_fly_journey_tests.cpp
        tests/viewport_pacing.cpp
        tests/viewport_pacing_tests.cpp
        tests/viewport_object_overlay_tests.cpp
        tests/viewport_far_camera_tests.cpp
        tests/mesh_silhouette_tests.cpp
        tests/orientation_widget_tests.cpp
        tests/design_token_tests.cpp
        tests/editor_style_tests.cpp
        tests/editor_style_platform_tests.cpp
        tests/theme_preference_tests.cpp
        tests/viewport_legibility_tests.cpp
        tests/viewport_overlay_layout_tests.cpp
        tests/viewport_debug_text_tests.cpp
        tests/viewport_toolbar_layout_tests.cpp
        tests/editor_icons_tests.cpp
        tests/editor_visual_consistency_tests.cpp
        tests/path_text_tests.cpp
        tests/state_view_tests.cpp
        tests/setup_guidance_tests.cpp
        tests/activity_chip_tests.cpp
        tests/captured_image_view_tests.cpp
        tests/viewport_frame_pump_tests.cpp
        tests/viewport_frame_source_tests.cpp
        tests/viewport_screenshot_tests.cpp
        tests/world_identity_tests.cpp
        tests/world_query_tests.cpp
        tests/world_data_authoring_tests.cpp tests/world_data_canvas_tests.cpp tests/world_data_fixture.cpp
        tests/world_data_window_tests.cpp
        tests/world_document_screens_tests.cpp
        tests/browser_import_tests.cpp
        tests/configuration_workspace_tests.cpp
        tests/audio_content_tests.cpp
        tests/score_editor_tests.cpp
        tests/startup_sound_tests.cpp
        tests/workspace_tests.cpp
        tests/project_store_tests.cpp
        tests/project_store_v2_tests.cpp
        tests/tool_process_tests.cpp
        tests/log_buffer_tests.cpp
        tests/timing_view_tests.cpp
        tests/controller_tests.cpp
        tests/document_history_tests.cpp
        tests/edit_history_tests.cpp
        tests/document_interaction_tests.cpp
        tests/content_import_gate_tests.cpp
        tests/content_browser_tests.cpp
        tests/world_json_references_tests.cpp
        tests/luau_script_references_tests.cpp
        tests/project_setup_dialog_tests.cpp
        tests/first_person_starter_tests.cpp
        tests/first_play_fixture_tests.cpp
        tests/first_play_study_tests.cpp
        tests/play_start_timing_tests.cpp
        tests/play_hosted_capture_tests.cpp
        tests/play_setup_tests.cpp
        tests/kit_assembly_tests.cpp
        tests/play_sky_controls_tests.cpp
        tests/play_spawn_footing_tests.cpp
        tests/world_map_tests.cpp
        tests/browser_folder_tests.cpp
        tests/engine_pin_tests.cpp
        tests/project_lifecycle_tests.cpp
        tests/workspace_layout_tests.cpp
        tests/editor_shell_tests.cpp
        tests/rendering_workspace_navigation_tests.cpp
        tests/command_palette_tests.cpp
        tests/editor_guides_tests.cpp
        tests/keyboard_navigation_tests.cpp
        tests/recent_projects_tests.cpp
        tests/source_watch_tests.cpp
        tests/script_workspace_tests.cpp
        tests/play_capture_tests.cpp
        tests/renderer_workspace_tests.cpp tests/render_graph_template_tests.cpp
        tests/render_graph_node_menu_tests.cpp
        tests/render_graph_rename_tests.cpp
        tests/render_graph_default_tests.cpp
        tests/render_graph_canvas_tests.cpp tests/render_graph_navigation_tests.cpp tests/render_graph_history_tests.cpp tests/render_graph_layout_tests.cpp tests/render_graph_execution_plan_tests.cpp tests/render_graph_comment_tests.cpp tests/render_graph_reroute_tests.cpp tests/render_graph_resource_inspection_tests.cpp
        tests/render_graph_canvas_feedback_tests.cpp
        tests/render_graph_diagnostic_tests.cpp tests/render_graph_diagnostic_navigation_tests.cpp
        tests/browser_viewport_backend_tests.cpp
        tests/texture_inspection_tests.cpp
        tests/external_code_editor_tests.cpp
        tests/live_journey_tests.cpp
        tests/macos_journey_tests.cpp
        tests/render_callback_journey_tests.cpp
        tests/cooked_gltf_delivery_tests.cpp
        tests/world_release_journey_tests.cpp
        tests/native_session_listener.cpp
        # MainWindow compiles here without the application's crash capture; see ludus_editor_application.
        src/main_window.cpp)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        # The instrumented World workspace suite can exceed MSVC's default COFF section limit.
        set_property(SOURCE tests/world_workspace_tests.cpp APPEND PROPERTY COMPILE_OPTIONS /bigobj)
    endif()
    # Keep the small software rasterizer only as an independent test oracle.
    target_sources(ludus_editor_tests PRIVATE src/software_viewport.cpp)
    add_dependencies(ludus_editor_tests ludus_weather_player ludus_climate_player)
    if(TARGET ludus_pose_link_checks)
        add_dependencies(ludus_editor_tests ludus_pose_link_checks)
    endif()
    set_property(SOURCE tests/world_climate_generation_tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS "LUDUS_CLIMATE_PLAYER=\"$<TARGET_FILE:ludus_climate_player>\"")
    set_property(SOURCE tests/world_environment_tests.cpp tests/world_environment_comparison_tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS "LUDUS_WEATHER_PLAYER=\"$<TARGET_FILE:ludus_weather_player>\"")
    set_target_properties(ludus_editor_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/support" "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/modules/audio/tests" "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/traversal")
    target_compile_definitions(ludus_editor_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        "LUDUS_EDITOR_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
        "LUDUS_EDITOR_PROJECT_ROOT=\"${PROJECT_SOURCE_DIR}\""
        "LUDUS_ENVIRONMENT_PACKS_DIR=\"${PROJECT_SOURCE_DIR}/modules/content/environment_pack/packs\""
        "LUDUS_EDITOR_TEST_SLANG=\"${LUDUS_SLANG_COMPILER}\""
        "LUDUS_EDITOR_TEST_SPIRV_CROSS=\"${LUDUS_SPIRV_CROSS}\""
        # The configured spirv-val (empty without one), for tests that build SPIR-V profiles.
        "LUDUS_EDITOR_TEST_SPIRV_VALIDATOR=\"${LUDUS_SPIRV_VALIDATOR}\"")
    if(TARGET luslc)
        set_property(SOURCE tests/world_data_canvas_tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS
            "LUDUS_EDITOR_TEST_LUSLC=\"$<TARGET_FILE:luslc>\"")
    endif()
    target_compile_definitions(ludus_editor_tests PRIVATE
        "LUDUS_EDITOR_SDK_MANIFEST=\"${PROJECT_BINARY_DIR}/cmake/LudusSdkManifest.json\"")
    # The cooked World that the installed SDK's foliage consumer mounts (tests/sdk_consumer/cooked_foliage).
    add_custom_target(ludus_generate_cooked_foliage
        COMMAND "${CMAKE_COMMAND}" -E env ${editor_test_environment} LUDUS_UPDATE_COOKED_FOLIAGE=1
            "$<TARGET_FILE:ludus_editor_tests>" "[sdk-scene]"
        COMMENT "Cooking the SDK consumer's foliage scene and its export manifest"
        VERBATIM)
    add_test(NAME ludus_sdk_foliage_scene_current COMMAND ludus_editor_tests "[sdk-scene]")
    set_tests_properties(ludus_sdk_foliage_scene_current PROPERTIES LABELS "editor;generated-source" TIMEOUT 60
        ENVIRONMENT "${editor_test_environment}")
    # TOML authoring is an optional Python 3.11+ native tools workflow.
    if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND Python3_VERSION VERSION_GREATER_EQUAL "3.11")
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_CONFIGURATION_TEST_HOST=\"$<TARGET_FILE:ludus_game_host_app>\""
            "LUDUS_CONFIGURATION_TEST_MODULE=\"$<TARGET_FILE:ludus_game_fixture_A>\"")
        if(APPLE)
            target_compile_definitions(ludus_editor_tests PRIVATE "LUDUS_CONFIGURATION_TEST_DSYMUTIL=\"${LUDUS_DSYMUTIL}\"")
        endif()
        add_dependencies(ludus_editor_tests ludus_game_host_app ludus_game_fixture_A)
    endif()
    if(TARGET ludus_editor_vorbis_fixture)
        add_dependencies(ludus_editor_tests ludus_editor_vorbis_fixture)
    endif()
    # The document core's tests carry the editor label, and CI lanes that build only ludus_editor_tests select editor
    # tests by label, so building the editor tests also builds the document core's test executables.
    foreach(document_core_test_target IN ITEMS ludus_editor_document_core_tests ludus_editor_document_fixture)
        if(TARGET ${document_core_test_target})
            add_dependencies(ludus_editor_tests ${document_core_test_target})
        endif()
    endforeach()
    # Substitute SDKs in the render-graph build tests copy the installed shader-helper layout from here.
    set(editor_test_render_graph_helper "${CMAKE_CURRENT_BINARY_DIR}/render-graph-helper/ludus_editor_tests")
    _ludus_stage_render_graph_helpers("${editor_test_render_graph_helper}")
    target_compile_definitions(ludus_editor_tests PRIVATE
        "LUDUS_EDITOR_TEST_RENDER_GRAPH_HELPER=\"${editor_test_render_graph_helper}\"")
    target_link_libraries(ludus_editor_tests
        PRIVATE
            ${editor_application_objects}
            ${editor_application_resources}
            ${editor_world_demo_libraries}
            Ludus::RenderGraphFormat
            ludus_editor_core
            ludus_editor_code
            Qt6::Core
            Qt6::Gui
            Qt6::Widgets
            Qt6::Test
            Ludus::FoundationBase
            Ludus::FoundationMemory
            Ludus::FoundationLogging
            Ludus::FoundationProfiling
            Ludus::FoundationTime
            Ludus::AudioContent
            Ludus::FoundationConfigJson
            Ludus::RuntimeConfiguration
            Ludus::RuntimeConfigurationSchemas
            Ludus::FoundationMath
            Ludus::GameplayCamera
            Ludus::PhysicalCameraSource
            Ludus::GameplayWorld
            Ludus::GraphicsRenderer
            Ludus::Resources
            Ludus::FoundationParsingJson
            # World climates must cook to the golden weather corpus climate.
            ludus_weather_golden_corpus
            # Show cooked pages must cook the terrain readback corpus revision.
            ludus_terrain_readback_corpus
            ludus_terrain_stream_route
            Ludus::GameplayWeather
            Catch2::Catch2)
    ludus_apply_project_defaults(ludus_editor_tests)
    target_link_libraries(ludus_editor_tests PRIVATE Ludus::Platform)
    if(TARGET ludus_player_ambience)
        # Walks one prepared World as Play and as an exported app.
        target_link_libraries(ludus_editor_tests PRIVATE ludus_player_ambience)
        target_compile_definitions(ludus_editor_tests PRIVATE LUDUS_EDITOR_AMBIENCE_AUDITION=1)
    endif()
    if(LUDUS_EDITOR_WORLD_DEMO)
        # The World Demo sample's editor journeys; with the option OFF the tests compile nothing from apps/world_demo.
        target_sources(ludus_editor_tests PRIVATE
            tests/world_demo_support_listener.cpp
            tests/world_demo_sprite_tests.cpp
            tests/world_demo_workspace_tests.cpp
            tests/world_assembly_panel_tests.cpp
            tests/world_scatter_panel_tests.cpp)
        target_compile_definitions(ludus_editor_tests PRIVATE LUDUS_EDITOR_WORLD_DEMO=1
            LUDUS_WORLD_SPRITE_FIXTURES="${PROJECT_SOURCE_DIR}/apps/world_demo/tests/sprites")
    endif()
    if(WIN32)
        target_link_libraries(ludus_editor_tests PRIVATE Ludus::FoundationFilesystem)
    endif()
    target_link_libraries(ludus_editor_tests PRIVATE Ludus::SceneCook Ludus::FoundationThreading ludus_stb_image)
    # The runtime's synthetic element provider stands in for a production adapter in the World Data tests.
    target_link_libraries(ludus_editor_tests PRIVATE ludus_world_data_shared_tests)
    # The tests also replay committed migration manifests to produce version-2 World fixtures.
    target_link_libraries(ludus_editor_tests PRIVATE Ludus::ContentIdentity Ludus::GameplayPlayableWorld)
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT APPLE)
        target_link_libraries(ludus_editor_tests PRIVATE Ludus::FoundationTime)
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW)
        target_sources(ludus_editor_tests PRIVATE tests/directional_near_world_tests.cpp
            tests/surface_chart_corner_tests.cpp)
        target_link_libraries(ludus_editor_tests PRIVATE Ludus::GraphicsRhi Qt6::Quick)
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT WIN32)
        target_sources(ludus_editor_tests PRIVATE tests/world_lighting_latency_tests.cpp
            tests/world_depth_separation_tests.cpp
            tests/voxel_world_tests.cpp
            tests/voxel_edit_tests.cpp
            tests/world_grid_save_tests.cpp)
        target_link_libraries(ludus_editor_tests PRIVATE Ludus::ContentVoxel ludus_voxel_golden_corpus)
        if(LUDUS_VOXEL_GI_STUDY)
            target_sources(ludus_editor_tests PRIVATE tests/voxel_gi/replay.cpp)
            target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/first_person_player"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests")
            target_link_libraries(ludus_editor_tests PRIVATE ludus_player_renderer)
        endif()
        # The preview definitions, compiled shaders, render-graph host fixture (whose package
        # path editor_renderer_static_RUNTIME_PACKAGE names) and reference queries come with
        # ludus_editor_application.
        target_sources(ludus_editor_tests PRIVATE tests/preview_shader_reload_tests.cpp)
        target_sources(ludus_editor_tests PRIVATE tests/live_camera_tests.cpp tests/virtual_camera_tests.cpp tests/viewport_reference_capture_tests.cpp
            tests/static_groom_tests.cpp
            tests/reference_comparison_tests.cpp
            tests/rendering_experiment_tests.cpp
            tests/reconstruction_comparison_tests.cpp)
        if(APPLE)
            include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/wave_fft/graph.cmake")
            ludus_compile_wave_fft_capture(ludus_editor_tests)
            target_sources(ludus_editor_tests PRIVATE tests/wave_fft_capture_tests.cpp)
        endif()
        get_target_property(editor_reference_cold_timeout Ludus::GraphicsRenderer LUDUS_REFERENCE_TEST_COLD_TIMEOUT_SECONDS)
        target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/tests")
        set_source_files_properties(tests/viewport_reference_capture_tests.cpp tests/static_groom_tests.cpp tests/render_graph_preview_tests.cpp
            tests/world_aperture_tests.cpp tests/reconstruction_comparison_tests.cpp PROPERTIES COMPILE_DEFINITIONS
            "LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS=${editor_reference_cold_timeout}")
        target_sources(ludus_editor_tests PRIVATE tests/viewport_performance_tests.cpp tests/viewport_density_tests.cpp
            tests/render_graph_preview_tests.cpp tests/restir_benchmark_tests.cpp
            tests/raster_mesh_light_benchmark_tests.cpp tests/render_graph_capture_profile_tests.cpp
            tests/large_world_sky_tests.cpp tests/light_overflow_viewport_tests.cpp
            tests/shadow_completion_viewport_tests.cpp tests/default_preview_load_tests.cpp
            tests/render_graph_library_capture_tests.cpp tests/render_script_journey_tests.cpp
            tests/render_logic_journey_tests.cpp)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_RENDER_GRAPH_FIXTURE=\"${editor_renderer_static_RUNTIME_PACKAGE}\"")
        # Keep real native shader compilation outside the shared widget shard deadline.
        add_test(NAME ludus_editor_cpu_graph COMMAND ludus_editor_tests "[cpu-graph-editor]")
        set_tests_properties(ludus_editor_cpu_graph PROPERTIES LABELS "editor;render-graph;cpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 600 RESOURCE_LOCK ludus_editor)
        if(TARGET ludus_light_transformer_preview_fixture)
            add_dependencies(ludus_editor_tests ludus_light_transformer_preview_fixture)
            set_property(SOURCE tests/render_graph_preview_tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS
                LUDUS_EDITOR_MODEL_PACKAGE="$<TARGET_PROPERTY:ludus_light_transformer_preview_fixture,GRAPH_PACKAGE>"
                LUDUS_EDITOR_MODEL_ENCODER="$<TARGET_PROPERTY:ludus_light_transformer_preview_fixture,ENCODER_ASSET>"
                LUDUS_EDITOR_MODEL_DECODER="$<TARGET_PROPERTY:ludus_light_transformer_preview_fixture,DECODER_ASSET>")
        endif()
        if(TARGET ludus_dynamic_ray_replay)
            target_sources(ludus_editor_tests PRIVATE tests/dynamic_ray_world_tests.cpp)
            target_link_libraries(ludus_editor_tests PRIVATE ludus_dynamic_ray_replay)
            get_target_property(replay_timeout ludus_dynamic_ray_replay LUDUS_REPLAY_TIMEOUT)
            add_test(NAME ludus_editor_dynamic_ray_world COMMAND ludus_editor_tests "[rt3-world]")
            set_tests_properties(ludus_editor_dynamic_ray_world PROPERTIES LABELS "editor;renderer;gpu;ray"
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT "${replay_timeout}"
                SKIP_REGULAR_EXPRESSION [=[\[capability-unavailable:inline-ray-queries\]]=])
        endif()
        set(editor_ray_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/raytracing")
        set(editor_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/render-graph-host/raytracing")
        ludus_stage_render_graph_inputs("${editor_ray_source}" "${editor_ray_staged}")
        # Exercise the canonical editable forward template through the World preview path.
        set(editor_forward_source "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/forward_lit")
        include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/patch_seam/graph.cmake")
        ludus_compile_patch_seam_graph(ludus_editor_tests "${editor_forward_source}")
        target_sources(ludus_editor_tests PRIVATE tests/patch_seam_viewport_tests.cpp
            tests/terrain_material_trial.cpp
            tests/terrain_layers_trial.cpp
            tests/terrain_motion_viewport_tests.cpp)
        target_link_libraries(ludus_editor_tests PRIVATE ludus_graphics_terrain_test_fixtures)
        target_compile_definitions(ludus_editor_tests PRIVATE
            LUDUS_PATCH_SEAM_VERIFY="${PROJECT_SOURCE_DIR}/tests/sdk_consumer/patch_seam/verify.py"
            LUDUS_PATCH_SEAM_PYTHON="${Python3_EXECUTABLE}")
        set(editor_forward_staged "${CMAKE_CURRENT_BINARY_DIR}/forward-lit-inputs")
        foreach(file main.lurender.json rasterize.lurender.json main_shaders/geometry.lusl main_shaders/color.lusl)
            configure_file("${editor_forward_source}/${file}" "${editor_forward_staged}/${file}" COPYONLY)
        endforeach()
        set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\", \"wgsl\"]")
        if(APPLE)
            set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\", \"wgsl\"]")
        endif()
        configure_file("${editor_forward_source}/main.lushader.json.in"
            "${editor_forward_staged}/main.lushader.json" @ONLY)
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_forward_lit
            MANIFEST "${editor_forward_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE=\"${editor_forward_lit_RUNTIME_PACKAGE}\"")
        # A stochastic ray fixture proves the editor schedules multiple samples of one revision.
        set(progressive_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_ray")
        set(progressive_staged "${CMAKE_CURRENT_BINARY_DIR}/progressive-ray-inputs")
        set(RG2_TEST_PROFILES "[\"spirv\", \"wgsl\"]")
        if(APPLE)
            set(RG2_TEST_PROFILES "[\"metal\", \"wgsl\"]")
        endif()
        configure_file("${editor_ray_source}/main.lushader.json.in"
            "${editor_ray_staged}/main.lushader.json" @ONLY)
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_renderer_ray
            MANIFEST "${editor_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_RAY_GRAPH_FIXTURE=\"${editor_renderer_ray_RUNTIME_PACKAGE}\"")
        if(APPLE)
            include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/dedicated_ray/graph.cmake")
            ludus_compile_dedicated_ray_graph(ludus_editor_tests "${RG2_TEST_PROFILES}")
            target_compile_definitions(ludus_editor_tests PRIVATE
                LUDUS_DEDICATED_RAY_WORLD="${PROJECT_SOURCE_DIR}/tests/sdk_consumer/raster_baseline/cube.world.json"
                LUDUS_DEDICATED_RAY_WORLD_ROOT="${PROJECT_SOURCE_DIR}/examples/live-edit-game")
        endif()
        # The same sources' diagnostic capture variant, as `render-graph ray-path-capture` cooks it.
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_renderer_ray_capture
            MANIFEST "${editor_ray_staged}/main.lushader.json" RAY_PATH_CAPTURE RAY_PATH_CAPTURE_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_RAY_CAPTURE_FIXTURE=\"${editor_renderer_ray_capture_RAY_PATH_CAPTURE_PACKAGE}\"")
        # A software TriangleLoop graph and its capture variant: capture without native ray queries.
        set(editor_software_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/software-ray-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/traversal_parity"
            "${editor_software_ray_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_software_ray
            MANIFEST "${editor_software_ray_staged}/main.lushader.json" CONFIGURATION TriangleLoop RUNTIME_PACKAGE)
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_software_ray_capture
            MANIFEST "${editor_software_ray_staged}/main.lushader.json" CONFIGURATION TriangleLoop
            RAY_PATH_CAPTURE RAY_PATH_CAPTURE_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_SOFTWARE_RAY_GRAPH_FIXTURE=\"${editor_software_ray_RUNTIME_PACKAGE}\""
            "LUDUS_EDITOR_SOFTWARE_RAY_CAPTURE_FIXTURE=\"${editor_software_ray_capture_RAY_PATH_CAPTURE_PACKAGE}\"")
        # A graph that reads host-published World Data: unpublished in the preview tests, mapped in the Editor in
        # world_data_canvas_tests.cpp.
        set(editor_external_inputs "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/external_inputs")
        set(editor_external_inputs_staged "${CMAKE_CURRENT_BINARY_DIR}/external-input-fixture")
        set(editor_external_inputs_profile spirv)
        if(APPLE)
            set(editor_external_inputs_profile metal)
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${editor_external_inputs}/prepare.py"
            "${editor_external_inputs}/directions.lusl"
            "${editor_external_inputs}/knife.lusl" "${editor_external_inputs}/knife_cell.luslh"
            "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/world_records/records.luslh")
        execute_process(COMMAND "${Python3_EXECUTABLE}" "${editor_external_inputs}/prepare.py"
            "${editor_external_inputs_staged}" ${editor_external_inputs_profile} COMMAND_ERROR_IS_FATAL ANY)
        set(editor_detector "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/virtual_detector")
        file(GLOB_RECURSE editor_detector_inputs CONFIGURE_DEPENDS "${editor_detector}/*")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${editor_detector_inputs}
            "${editor_external_inputs}/prepare_slits.py" "${editor_external_inputs}/slits.lusl")
        execute_process(COMMAND "${Python3_EXECUTABLE}" "${editor_external_inputs}/prepare_slits.py"
            "${editor_external_inputs_staged}-slits" "${editor_detector}" ${editor_external_inputs_profile}
            COMMAND_ERROR_IS_FATAL ANY)
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_external_inputs
            MANIFEST "${editor_external_inputs_staged}/main.lushader.json" CONFIGURATION Directions RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_EXTERNAL_INPUT_GRAPH_FIXTURE=\"${editor_external_inputs_RUNTIME_PACKAGE}\""
            "LUDUS_EDITOR_EXTERNAL_INPUT_GRAPH_SOURCE=\"${editor_external_inputs_staged}\"")
        # The saved World label baseline's package: an exact visibility label export and the matching
        # flat colour export. The Linux CI raster baseline copies it beside the relocated SDK app, so the
        # Editor and the app capture the same bytes.
        set(editor_label_baseline_staged "${CMAKE_CURRENT_BINARY_DIR}/label-baseline-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/raster_baseline/labels"
            "${editor_label_baseline_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_label_baseline
            MANIFEST "${editor_label_baseline_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_LABEL_GRAPH_FIXTURE=\"${editor_label_baseline_RUNTIME_PACKAGE}\"")
        # The saved World masked baseline's package: an opaque and a masked visibility producer, their labels export,
        # an instance-coloured resolve and a forward control without the split. The Linux CI raster baseline copies
        # it beside the relocated SDK app.
        set(editor_masked_baseline_fixture "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/raster_baseline/masked")
        set(editor_masked_baseline_staged "${CMAKE_CURRENT_BINARY_DIR}/masked-baseline-inputs")
        ludus_stage_render_graph_fixture("${editor_masked_baseline_fixture}" "${editor_masked_baseline_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_masked_baseline
            MANIFEST "${editor_masked_baseline_staged}/main.lushader.json" RUNTIME_PACKAGE)
        # Its negative control: the same graph with a visibility producer whose coverage is deliberately mismatched.
        set(editor_masked_mismatched_staged "${CMAKE_CURRENT_BINARY_DIR}/masked-mismatched-baseline-inputs")
        ludus_stage_render_graph_fixture("${editor_masked_baseline_fixture}" "${editor_masked_mismatched_staged}"
            masked.slang)
        ludus_stage_render_graph_inputs("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/raster_baseline/masked_mismatched"
            "${editor_masked_mismatched_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_masked_mismatched_baseline
            MANIFEST "${editor_masked_mismatched_staged}/main.lushader.json" RUNTIME_PACKAGE)
        set(editor_transparent_staged "${CMAKE_CURRENT_BINARY_DIR}/transparent-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/transparent"
            "${editor_transparent_staged}")
        ludus_stage_render_graph_inputs("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/offscreen/main_shaders"
            "${editor_transparent_staged}/main_shaders")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_transparent
            MANIFEST "${editor_transparent_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            LUDUS_EDITOR_TRANSPARENT_GRAPH_FIXTURE="${editor_transparent_RUNTIME_PACKAGE}")
        # The same graph with declared receivers, for the World edits that the installed runtime consumer also runs
        # (tests/sdk_consumer/scene_lifecycle.h).
        set(editor_scene_domains_staged "${CMAKE_CURRENT_BINARY_DIR}/scene-domains-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_domains"
            "${editor_scene_domains_staged}")
        ludus_stage_render_graph_inputs("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/offscreen/main_shaders"
            "${editor_scene_domains_staged}/main_shaders")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_scene_domains
            MANIFEST "${editor_scene_domains_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            LUDUS_EDITOR_SCENE_DOMAINS_GRAPH_FIXTURE="${editor_scene_domains_RUNTIME_PACKAGE}")
        # RG4b: the transparent pair with a final depth discard, and its control that samples the opaque color
        # between the two passes, for the World viewport's serial and merged ordered-graph recording.
        foreach(editor_merge_kind IN ITEMS merge merge_split)
            set(editor_merge_staged "${CMAKE_CURRENT_BINARY_DIR}/${editor_merge_kind}-inputs")
            ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/${editor_merge_kind}"
                "${editor_merge_staged}")
            ludus_stage_render_graph_inputs("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/offscreen/main_shaders"
                "${editor_merge_staged}/main_shaders")
            ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_${editor_merge_kind}
                MANIFEST "${editor_merge_staged}/main.lushader.json" RUNTIME_PACKAGE)
            string(TOUPPER "${editor_merge_kind}" editor_merge_constant)
            target_compile_definitions(ludus_editor_tests PRIVATE
                LUDUS_EDITOR_${editor_merge_constant}_GRAPH_FIXTURE="${editor_${editor_merge_kind}_RUNTIME_PACKAGE}")
        endforeach()
        # A graph whose masked techniques read the per-draw Mask.Threshold value, for World coverage and its repair.
        set(editor_masked_visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/masked-visibility-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/masked_visibility"
            "${editor_masked_visibility_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_masked_visibility
            MANIFEST "${editor_masked_visibility_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_MASKED_GRAPH_FIXTURE=\"${editor_masked_visibility_RUNTIME_PACKAGE}\"")
        target_sources(ludus_editor_tests PRIVATE tests/ray_path_inspection_tests.cpp tests/rt1_ray_path_tests.cpp)
        ludus_stage_render_graph_fixture("${progressive_source}" "${progressive_staged}")
        configure_file("${progressive_source}/main_shaders/progressive_closest.slang"
            "${progressive_staged}/main_shaders/closest.slang" COPYONLY)
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_progressive_ray
            MANIFEST "${progressive_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE=\"${editor_progressive_ray_RUNTIME_PACKAGE}\"")
        # The Reference window's Render graph source and comparisons, refreshed in slices (#4026).
        target_sources(ludus_editor_tests PRIVATE tests/reference_capture_refresh_tests.cpp)
        # The polygonal-light template: a scene with more emissive triangles than its interactive budget makes the
        # viewport name the visibility budget as the failure reason.
        set(polygonal_light_source "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/polygonal_light_sampling")
        set(polygonal_light_staged "${CMAKE_CURRENT_BINARY_DIR}/polygonal-light-inputs")
        ludus_stage_render_graph_fixture("${polygonal_light_source}" "${polygonal_light_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_polygonal_light
            MANIFEST "${polygonal_light_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_POLYGONAL_LIGHT_FIXTURE=\"${editor_polygonal_light_RUNTIME_PACKAGE}\"")
        # Hidden measurement: the Editor's frame interval while a capture shares the viewport's GPU (#3214).
        target_sources(ludus_editor_tests PRIVATE tests/capture_ui_frame_interval_tests.cpp)
        # The compute ray-tracing template is the general graph of the project-material provider World (#1310): it
        # renders the built-in control and the project's Oren-Nayar program with unchanged source.
        set(compute_ray_source "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/compute_ray_tracing")
        set(compute_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/compute-ray-tracing-inputs")
        ludus_stage_render_graph_fixture("${compute_ray_source}" "${compute_ray_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_compute_ray_tracing
            MANIFEST "${compute_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
        set(mixed_geometry_staged "${CMAKE_CURRENT_BINARY_DIR}/mixed-geometry-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/mixed_geometry" "${mixed_geometry_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_mixed_geometry
            MANIFEST "${mixed_geometry_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_MIXED_GEOMETRY_FIXTURE=\"${editor_mixed_geometry_RUNTIME_PACKAGE}\"")
        # The same graph after Declare Used Roles: its Scene states the classes that the ray pass serves.
        set(mixed_declared_staged "${CMAKE_CURRENT_BINARY_DIR}/mixed-geometry-declared-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/mixed_geometry" "${mixed_declared_staged}")
        file(READ "${mixed_declared_staged}/main.lurender.json" mixed_declared_graph)
        set(mixed_classes "[\"Opaque\", \"Analytic\", \"Voxel\", \"Field\"]")
        string(REPLACE "\"kind\": \"Scene\""
            "\"kind\": \"Scene\", \"domains\": {\"receiver\": ${mixed_classes}, \"blocker\": ${mixed_classes}}"
            mixed_declared_graph "${mixed_declared_graph}")
        file(WRITE "${mixed_declared_staged}/main.lurender.json" "${mixed_declared_graph}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_mixed_geometry_declared
            MANIFEST "${mixed_declared_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_MIXED_GEOMETRY_DECLARED_FIXTURE=\"${editor_mixed_geometry_declared_RUNTIME_PACKAGE}\"")
        # The World's virtual detector, measured by its graph and compared in the Detector tab (#3689).
        set(virtual_detector_staged "${CMAKE_CURRENT_BINARY_DIR}/virtual-detector-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/virtual_detector" "${virtual_detector_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_virtual_detector
            MANIFEST "${virtual_detector_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_VIRTUAL_DETECTOR_FIXTURE=\"${editor_virtual_detector_RUNTIME_PACKAGE}\"")
        # The same World's planar mask, read by a graph that does not use the detector's estimator (#4166).
        set(planar_mask_staged "${CMAKE_CURRENT_BINARY_DIR}/planar-mask-inputs")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/planar_mask" "${planar_mask_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_planar_mask
            MANIFEST "${planar_mask_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_PLANAR_MASK_FIXTURE=\"${editor_planar_mask_RUNTIME_PACKAGE}\"")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_compute_bvh
            MANIFEST "${compute_ray_staged}/main.lushader.json" CONFIGURATION ComputeBvh RUNTIME_PACKAGE)
        # Paired TriangleLoop variant of the exact same compute ray-tracing graph for bounded experiment tests.
        set(compute_triangle_staged "${CMAKE_CURRENT_BINARY_DIR}/compute-triangle-loop-inputs")
        ludus_stage_render_graph_fixture("${compute_ray_source}" "${compute_triangle_staged}")
        file(READ "${compute_triangle_staged}/main.lurender.json" compute_triangle_graph)
        string(REPLACE "\"id\": \"ComputeBvh\"" "\"id\": \"TriangleLoop\"" compute_triangle_graph "${compute_triangle_graph}")
        string(REPLACE "\"PrimaryTraversal\": \"ComputeBvh\"" "\"PrimaryTraversal\": \"TriangleLoop\"" compute_triangle_graph "${compute_triangle_graph}")
        string(REPLACE "\"ShadeTraversal\": \"ComputeBvh\"" "\"ShadeTraversal\": \"TriangleLoop\"" compute_triangle_graph "${compute_triangle_graph}")
        file(WRITE "${compute_triangle_staged}/main.lurender.json.tmp" "${compute_triangle_graph}")
        file(COPY_FILE "${compute_triangle_staged}/main.lurender.json.tmp"
            "${compute_triangle_staged}/main.lurender.json" ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_compute_triangle_loop
            MANIFEST "${compute_triangle_staged}/main.lushader.json" CONFIGURATION TriangleLoop RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_COMPUTE_RAY_GRAPH_FIXTURE=\"${editor_compute_ray_tracing_RUNTIME_PACKAGE}\""
            "LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE=\"${editor_compute_bvh_RUNTIME_PACKAGE}\""
            "LUDUS_EDITOR_COMPUTE_TRIANGLE_LOOP_GRAPH_FIXTURE=\"${editor_compute_triangle_loop_RUNTIME_PACKAGE}\"")
        target_sources(ludus_editor_tests PRIVATE tests/project_material_provider_tests.cpp tests/guided_fg_world_tests.cpp)
        # The same sources' frame capture profile, as `render-graph capture-profile` cooks it.
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_progressive_ray_capture
            MANIFEST "${progressive_staged}/main.lushader.json" CAPTURE_PROFILE_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_PROGRESSIVE_CAPTURE_PROFILE_FIXTURE=\"${editor_progressive_ray_capture_CAPTURE_PROFILE_PACKAGE}\"")
        # The point-and-line template captured through a library capture root, as `render-graph capture-library`
        # writes it. Its captured lineSampling Export is not the package's first exported colour.
        set(library_capture_source "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/salesin_jarosz_lines")
        set(library_capture_staged "${CMAKE_CURRENT_BINARY_DIR}/library-capture-inputs")
        ludus_stage_render_graph_fixture("${library_capture_source}" "${library_capture_staged}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/render_graph_library_capture.py")
        execute_process(COMMAND "${Python3_EXECUTABLE}" -c
            "import sys; sys.path.insert(0, sys.argv[1]); from ludus_tools import render_graph_library_capture as capture; capture.write_capture_sources(sys.argv[2], 'main.lushader.json', 'library.lurender.json', 'PointLineMis', 'lineSampling')"
            "${PROJECT_SOURCE_DIR}/scripts/python" "${library_capture_staged}"
            RESULT_VARIABLE library_capture_status ERROR_VARIABLE library_capture_error)
        if(NOT library_capture_status EQUAL 0)
            message(FATAL_ERROR "Cannot write the library capture fixture root: ${library_capture_error}")
        endif()
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_library_capture
            MANIFEST "${library_capture_staged}/capture.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_LIBRARY_CAPTURE_FIXTURE=\"${editor_library_capture_RUNTIME_PACKAGE}\"")
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT APPLE AND NOT WIN32)
        target_sources(ludus_editor_tests PRIVATE tests/offscreen_viewport_tests.cpp tests/vulkan_viewport_tests.cpp)
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT EMSCRIPTEN)
        target_sources(ludus_editor_tests PRIVATE tests/play_viewport_source_tests.cpp)
        if(TARGET ludus_first_person_player)
            if(LUDUS_BUILD_BEHAVIOR)
                target_sources(ludus_editor_tests PRIVATE tests/flashlight_viewport_tests.cpp)
            endif()
            set(player_fixture "${CMAKE_CURRENT_BINARY_DIR}/first-person-fixture.luplay")
            set(player_fixture_script "${PROJECT_SOURCE_DIR}/apps/first_person_player/tests/native_fixture.py")
            add_custom_command(OUTPUT "${player_fixture}"
                COMMAND "${Python3_EXECUTABLE}" "${player_fixture_script}" --write "${player_fixture}"
                DEPENDS "${player_fixture_script}" VERBATIM)
            add_custom_target(ludus_first_person_fixture DEPENDS "${player_fixture}")
            add_dependencies(ludus_editor_tests ludus_first_person_player ludus_first_person_fixture)
            target_compile_definitions(ludus_editor_tests PRIVATE
                LUDUS_FIRST_PERSON_PLAYER="$<TARGET_FILE:ludus_first_person_player>"
                LUDUS_FIRST_PERSON_FIXTURE="${player_fixture}"
                # The hidden Play start timing case runs the editor's --prepare-world like the Play job; it skips
                # when the editor is not built.
                LUDUS_EDITOR_EXECUTABLE="$<TARGET_FILE:ludus_editor>")
        endif()
        if(TARGET ludus_rhi_hosted_producer)
            # A real hosted game: the RHI test producer renders a known colour into its hosted window.
            target_compile_definitions(ludus_editor_tests PRIVATE
                LUDUS_HOSTED_PRODUCER="$<TARGET_FILE:ludus_rhi_hosted_producer>")
            add_dependencies(ludus_editor_tests ludus_rhi_hosted_producer)
            target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/tests")
        endif()
        if(TARGET ludus_world_demo AND LUDUS_EDITOR_WORLD_DEMO)
            # The World-demo player: the journey plays it in the World viewport.
            target_compile_definitions(ludus_editor_tests PRIVATE
                LUDUS_WORLD_DEMO_PLAYER="$<TARGET_FILE:ludus_world_demo>")
            add_dependencies(ludus_editor_tests ludus_world_demo)
        endif()
    endif()
    if(APPLE AND LUDUS_EDITOR_RENDER_PREVIEW)
        target_sources(ludus_editor_tests PRIVATE tests/render_native_tests.mm tests/viewport_native_navigation.mm tests/lighting_room_tests.cpp)
        target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/examples/lighting-room/src")
        target_sources(ludus_editor_tests PRIVATE tests/mesh_shadow_world_tests.cpp)
        # Test-only GPU pixel oracle; no RHI private header enters editor production or the SDK.
        target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src")
        target_link_libraries(ludus_editor_tests PRIVATE "-framework Cocoa")
        # Native viewport acceptance uses the canonical MIS graph at both admitted group shapes.
        set(native_mis_saved_profiles "${LUDUS_DEFAULT_RENDER_GRAPH_PROFILES}")
        # Preserve the editor host's Metal/WGSL CPU interface identity; transport executes on Metal.
        set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\", \"wgsl\"]")
        set(editor_diffuse_source "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/hybrid_indirect_diffuse")
        set(editor_diffuse_staged "${CMAKE_CURRENT_BINARY_DIR}/hybrid-indirect-diffuse-inputs")
        ludus_stage_render_graph_fixture("${editor_diffuse_source}" "${editor_diffuse_staged}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_indirect_diffuse
            MANIFEST "${editor_diffuse_staged}/main.lushader.json" RUNTIME_PACKAGE)
        target_compile_definitions(ludus_editor_tests PRIVATE
            LUDUS_EDITOR_INDIRECT_DIFFUSE_PACKAGE="${editor_indirect_diffuse_RUNTIME_PACKAGE}")
        target_include_directories(ludus_editor_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
        foreach(shape IN ITEMS LINEAR TILED)
            set(mis_source "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/veach_guibas_mis")
            set(mis_staged "${CMAKE_CURRENT_BINARY_DIR}/native-mis-inputs/${shape}")
            ludus_stage_render_graph_fixture("${mis_source}" "${mis_staged}" library.lurender.json)
            file(READ "${mis_source}/library.lurender.json" mis_library)
            if(shape STREQUAL TILED)
                string(REPLACE "\"state\": {}" "\"state\": {\"group_size\": [8, 8, 1]}" mis_library "${mis_library}")
            else()
                string(REPLACE "\"state\": {}" "\"state\": {\"group_size\": [64, 1, 1]}" mis_library "${mis_library}")
            endif()
            # Qualify native presentation and GPU transport without requiring the
            # hosted Metal device's optional native acceleration-structure capability.
            string(JSON mis_node_count LENGTH "${mis_library}" configurations 0 nodes)
            math(EXPR mis_node_last "${mis_node_count} - 1")
            foreach(node_index RANGE ${mis_node_last})
                string(JSON node_kind GET "${mis_library}" configurations 0 nodes ${node_index} kind)
                if(node_kind STREQUAL "ComputePipeline")
                    string(JSON mis_library SET "${mis_library}" configurations 0 nodes ${node_index}
                        invocation traversal "\"ComputeBvh\"")
                endif()
            endforeach()
            file(WRITE "${mis_staged}.library.json" "${mis_library}")
            file(COPY_FILE "${mis_staged}.library.json" "${mis_staged}/library.lurender.json" ONLY_IF_DIFFERENT)
            ludus_compile_render_graph(TARGET ludus_editor_tests NAME "editor_native_mis_${shape}"
                MANIFEST "${mis_staged}/main.lushader.json" RUNTIME_PACKAGE)
            target_compile_definitions(ludus_editor_tests PRIVATE
                "LUDUS_EDITOR_MIS_${shape}_FIXTURE=\"${editor_native_mis_${shape}_RUNTIME_PACKAGE}\"")
        endforeach()
        set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "${native_mis_saved_profiles}")
    endif()
    if(APPLE)
        target_sources(ludus_editor_tests PRIVATE
            tests/viewport_relative_mouse_tests.mm)
        target_link_libraries(ludus_editor_tests PRIVATE "-framework AppKit" "-framework CoreGraphics")
        if(LUDUS_EDITOR_RENDER_PREVIEW AND TARGET ludus_rhi_hosted_producer)
            add_test(NAME ludus_editor_cocoa_pointer_journey COMMAND ludus_editor_tests "[relative-pointer]")
            set_tests_properties(ludus_editor_cocoa_pointer_journey PROPERTIES
                LABELS "editor;integration;macos;input" TIMEOUT 60 RESOURCE_LOCK ludus_editor
                ENVIRONMENT "QT_QPA_PLATFORM=cocoa" SKIP_RETURN_CODE 4)
        endif()
    endif()
    # Catch2 reports assertion failures by throwing; test targets (only) re-enable
    # exceptions. Engine/app targets above stay exception-free (-fno-exceptions).
    ludus_enable_test_exceptions(ludus_editor_tests)
    # Thanks to Catch2's authors, "Command line", test sharding:
    # https://github.com/catchorg/Catch2/blob/v3.4.0/docs/command-line.md#test-sharding
    # The 699-case suite takes 434 s locally and exhausts 600 s on macOS ASan.
    # Keep each case exactly once, with separate hang deadlines. Every shard of a target needs the same order,
    # since Catch2 splits the ordered list; callers pass that order with the filter.
    # A resource lock retains serial GPU/worker ownership even when CTest runs in parallel.
    function(ludus_add_editor_test_shards target_name shard_count timeout labels)
        math(EXPR last_shard "${shard_count} - 1")
        foreach(shard_index RANGE 0 ${last_shard})
            set(test_name "${target_name}_${shard_index}")
            add_test(NAME "${test_name}" COMMAND "${target_name}"
                --shard-count "${shard_count}" --shard-index "${shard_index}" --durations yes ${ARGN})
            set_tests_properties("${test_name}" PROPERTIES LABELS "${labels}" TIMEOUT "${timeout}"
                ENVIRONMENT "${editor_test_environment}" RESOURCE_LOCK ludus_editor)
        endforeach()
    endfunction()
    set(editor_shard_filter "~[cpu-graph-editor]~[reference-compute]~[patch-seam-capture]~[property-transactions]~[shared-renderable]~[wave-fft-capture]")
    string(APPEND editor_shard_filter "~[scene-publication]")
    add_test(NAME ludus_editor_scene_publication COMMAND ludus_editor_tests "[scene-publication]")
    set_tests_properties(ludus_editor_scene_publication PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_property_transactions COMMAND ludus_editor_tests "[property-transactions]")
    # The quick PR suite runs these widget fixtures without shared resources.
    set_tests_properties(ludus_editor_world_property_transactions PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_shared_renderable COMMAND ludus_editor_tests "[shared-renderable]")
    set_tests_properties(ludus_editor_world_shared_renderable PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    string(APPEND editor_shard_filter "~[ambience]~[world-bindings]~[world-switch]~[world-cells]~[world-query]~[sequence-rebind]~[sequence-timeline]")
    add_test(NAME ludus_editor_world_sequence_rebind COMMAND ludus_editor_tests "[sequence-rebind]")
    set_tests_properties(ludus_editor_world_sequence_rebind PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_sequence_timeline COMMAND ludus_editor_tests "[sequence-timeline]")
    set_tests_properties(ludus_editor_world_sequence_timeline PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_query COMMAND ludus_editor_tests "[world-query]")
    set_tests_properties(ludus_editor_world_query PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_ambience COMMAND ludus_editor_tests "[ambience]")
    set_tests_properties(ludus_editor_world_ambience PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_bindings COMMAND ludus_editor_tests "[world-bindings]")
    set_tests_properties(ludus_editor_world_bindings PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_cells COMMAND ludus_editor_tests "[world-cells]")
    set_tests_properties(ludus_editor_world_cells PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    string(APPEND editor_shard_filter "~[terrain-probe]")
    add_test(NAME ludus_editor_terrain_probe COMMAND ludus_editor_tests "[terrain-probe]")
    set_tests_properties(ludus_editor_terrain_probe PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    string(APPEND editor_shard_filter "~[terrain-stream]")
    add_test(NAME ludus_editor_terrain_stream COMMAND ludus_editor_tests "[terrain-stream]" -s)
    set_tests_properties(ludus_editor_terrain_stream PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    add_test(NAME ludus_editor_world_switch COMMAND ludus_editor_tests "[world-switch]")
    set_tests_properties(ludus_editor_world_switch PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    # Pull requests run the spacing lint too: batch 51732549471 was the first run to see two typed distances. It
    # takes 0.3 s, so the shards keep it as well; filtering it out would reshuffle their random order.
    add_test(NAME ludus_editor_spacing_lint COMMAND ludus_editor_tests "[spacing]")
    set_tests_properties(ludus_editor_spacing_lint PROPERTIES LABELS "unit;editor"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    if(WIN32)
        # This journey runs in ludus_editor_hosted_play with a native viewport.
        string(APPEND editor_shard_filter "~[native-hosted-frames]")
    endif()
    # Shards split the cases in declaration order, so the viewport measurement journeys all fell in shard 3: it took
    # 592.5 s and then 600 s of its 600 s under Linux ASan while the others took 24 to 184 s (batch 46724598024 and
    # the evidence for #2668). Reference capture and power measurements, about 211 s there, get their own test.
    set(editor_measurement_filter
        "[reference-capture]~[reference-compute],[reference-power]~[reference-compute],[world-power]~[reference-compute]")
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT WIN32)
        string(APPEND editor_shard_filter "~[detector-sweep]~[graph-failure-text]")
        add_test(NAME ludus_editor_detector_sweep COMMAND ludus_editor_tests "[detector-sweep]" --durations yes)
        set_tests_properties(ludus_editor_detector_sweep PROPERTIES LABELS "unit;editor"
            TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
        add_test(NAME ludus_editor_voxel_edits COMMAND ludus_editor_tests "[voxel-edit]~[world-grid-save]")
        set_tests_properties(ludus_editor_voxel_edits PROPERTIES LABELS "unit;editor"
            TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
        add_test(NAME ludus_editor_world_grid_saves COMMAND ludus_editor_tests "[world-grid-save]")
        set_tests_properties(ludus_editor_world_grid_saves PROPERTIES LABELS "unit;editor"
            TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
        string(APPEND editor_shard_filter "~[voxel-edit]")
        string(APPEND editor_shard_filter "~[reference-capture]~[reference-power]~[world-power]~[world-depth-separation]~[voxel-world]~[world-fog]")
        # Shard 3 still grew from 489.5 s to 596.0 s of its 600 s under Linux ASan (batch 50939666369 and run
        # 51030883391). Project graphs drawn in the World viewport were about half of it, so they get their own test.
        set(editor_world_graph_filter "${editor_shard_filter}~[.][world-graph]")
        string(APPEND editor_shard_filter "~[world-graph]")
        # This case builds a new project's graph without any cached stage, for more than 60 s on a slow macOS ASan
        # runner, where its shard already used 493.5 s of its 600 s (batch 52923160096).
        string(APPEND editor_shard_filter "~[automatic-tools]")
        add_test(NAME ludus_editor_automatic_graph_build COMMAND ludus_editor_tests "[automatic-tools]" --durations yes)
        set_tests_properties(ludus_editor_automatic_graph_build PROPERTIES LABELS "unit;editor"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 300 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
    endif()
    if(LUDUS_EDITOR_RENDER_PREVIEW AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        string(APPEND editor_shard_filter "~[resource-contract]")
        add_test(NAME ludus_editor_resource_contract COMMAND ludus_editor_tests "[resource-contract]")
        set_tests_properties(ludus_editor_resource_contract PROPERTIES LABELS "editor;gpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 300 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
    endif()
    ludus_add_software_vulkan_thread_stack(ludus_editor_tests)
    set(editor_shard_order --order decl)
    if(WIN32 AND LUDUS_ENABLE_ASAN)
        # Declaration order put most cases that build several editor windows in shard 2, which exceeded 900 s while
        # the others took 373 to 651 s (batch 51280036333). Keep the same name-hash order in every shard
        # so the slow cases stay distributed and the partitions cover the suite exactly once.
        set(editor_shard_order --order rand --rng-seed 3)
    endif()
    ludus_add_editor_test_shards(ludus_editor_tests "${editor_shard_count}" "${editor_shard_timeout}" "unit;editor"
        ${editor_shard_order} "${editor_shard_filter}")
    if(LUDUS_EDITOR_RENDER_PREVIEW AND NOT WIN32)
        # Give each cold GPU capture its own deadline, independent of the editor shard's other tests.
        get_target_property(editor_reference_case_timeout Ludus::GraphicsRenderer LUDUS_REFERENCE_TEST_CASE_TIMEOUT_SECONDS)
        add_test(NAME ludus_editor_rendering_workspace COMMAND ludus_editor_tests "[.rendering-workspace-gpu]")
        set_tests_properties(ludus_editor_rendering_workspace PROPERTIES LABELS "editor;gpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 300 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        add_test(NAME ludus_editor_world_depth_separation COMMAND ludus_editor_tests "[world-depth-separation]")
        set_tests_properties(ludus_editor_world_depth_separation PROPERTIES LABELS "editor;gpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 300 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        add_test(NAME ludus_editor_voxel_world COMMAND ludus_editor_tests "[voxel-world]")
        set_tests_properties(ludus_editor_voxel_world PROPERTIES LABELS "editor;gpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 300 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        add_test(NAME ludus_editor_patch_seam_capture COMMAND ludus_editor_tests "[patch-seam-capture]")
        set_tests_properties(ludus_editor_patch_seam_capture PROPERTIES LABELS "editor;geometry;gpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT 300 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        if(APPLE)
            add_test(NAME ludus_editor_metal_optical_fft COMMAND ludus_editor_tests "[wave-fft-capture]")
            set_tests_properties(ludus_editor_metal_optical_fft PROPERTIES LABELS "editor;macos;gpu"
                ENVIRONMENT "${editor_test_environment}" TIMEOUT 600 SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
            add_test(NAME ludus_editor_reference_adjoint_world COMMAND ludus_editor_tests
                "[reference-compute][adjoint-world]" --durations yes)
            set_tests_properties(ludus_editor_reference_adjoint_world PROPERTIES LABELS "unit;editor;macos;gpu"
                ENVIRONMENT "${editor_test_environment}" TIMEOUT "${editor_reference_case_timeout}"
                SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
            # G4: Apple inserts its capture layer only when MTL_CAPTURE_ENABLED is set at launch, and
            # the first trace of a process takes seconds to write.
            add_test(NAME ludus_editor_graphics_capture COMMAND ludus_editor_tests "[.graphics-capture]")
            set_tests_properties(ludus_editor_graphics_capture PROPERTIES LABELS "editor;macos;gpu"
                ENVIRONMENT "${editor_test_environment};MTL_CAPTURE_ENABLED=1" TIMEOUT 180 RESOURCE_LOCK ludus_editor)
        endif()
        # Compiling this case's ray kernels on the software adapter took 95 s in one run and more than its whole
        # 150 s limit (batch 52637081539), so it has its own deadline.
        add_test(NAME ludus_editor_graph_failure_text COMMAND ludus_editor_tests "[graph-failure-text]" --durations yes)
        set_tests_properties(ludus_editor_graph_failure_text PROPERTIES LABELS "unit;editor;gpu"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT "${editor_shard_timeout}" SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        # The fog journey draws full-size viewport images. Its fifteen had not finished after 295 s on Linux ASan's
        # software renderer when ludus_editor_world_graphs reached its 600 s (run 52431629007), so it draws six and
        # has its own deadline.
        add_test(NAME ludus_editor_world_fog COMMAND ludus_editor_tests "[world-fog]" --durations yes)
        set_tests_properties(ludus_editor_world_fog PROPERTIES LABELS "unit;editor"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT "${editor_shard_timeout}" SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        # Linux ASan's software renderer took 284, 394, 391 and 588 s for the measurements (the last in batch
        # 52673266554) and 414, 419 and 474 s for the World graphs.
        set(editor_measurement_timeout 600)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_ENABLE_ASAN)
            set(editor_measurement_timeout 900)
        endif()
        add_test(NAME ludus_editor_world_graphs COMMAND ludus_editor_tests --order decl
            "${editor_world_graph_filter}" --durations yes)
        set_tests_properties(ludus_editor_world_graphs PROPERTIES LABELS "unit;editor"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT "${editor_measurement_timeout}" SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        add_test(NAME ludus_editor_reference_measurements COMMAND ludus_editor_tests --order decl
            "${editor_measurement_filter}" --durations yes)
        set_tests_properties(ludus_editor_reference_measurements PROPERTIES LABELS "unit;editor"
            ENVIRONMENT "${editor_test_environment}" TIMEOUT "${editor_measurement_timeout}" SKIP_RETURN_CODE 4 RESOURCE_LOCK ludus_editor)
        # Pull requests run the window's layout case too: twice a pull request added a tab and only a batch saw
        # this case expect the old ones (last in batch 51999880000). It takes well under a second, so the
        # measurements keep it as well.
        add_test(NAME ludus_editor_reference_window_layout COMMAND ludus_editor_tests "[reference-capture][layout]")
        set_tests_properties(ludus_editor_reference_window_layout PROPERTIES LABELS "unit;editor"
            TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
        add_test(NAME ludus_editor_reference_emissive_patches COMMAND ludus_editor_tests
            "[reference-compute][emissive-patches]" --durations yes)
        add_test(NAME ludus_editor_reference_oracle_parity COMMAND ludus_editor_tests
            "[reference-compute][oracle-parity]" --durations yes)
        add_test(NAME ludus_editor_reference_sample_presets COMMAND ludus_editor_tests
            "[reference-compute][sample-presets]" --durations yes)
        add_test(NAME ludus_editor_reference_project_provider COMMAND ludus_editor_tests
            "[reference-compute][project-provider]" --durations yes)
        add_test(NAME ludus_editor_reference_static_groom COMMAND ludus_editor_tests
            "[reference-compute][static-groom]" --durations yes)
        add_test(NAME ludus_editor_reference_skin_bust COMMAND ludus_editor_tests
            "[reference-compute][skin-bust]" --durations yes)
        add_test(NAME ludus_editor_reference_aperture_power COMMAND ludus_editor_tests
            "[reference-compute][aperture]" --durations yes)
        add_test(NAME ludus_editor_reference_virtual_detector COMMAND ludus_editor_tests
            "[reference-compute][virtual-detector]" --durations yes)
        add_test(NAME ludus_editor_reference_window_pane COMMAND ludus_editor_tests
            "[reference-compute][pane-shadow]" --durations yes)
        set_tests_properties(ludus_editor_reference_emissive_patches ludus_editor_reference_oracle_parity
            ludus_editor_reference_sample_presets ludus_editor_reference_project_provider
            ludus_editor_reference_static_groom ludus_editor_reference_skin_bust ludus_editor_reference_aperture_power
            ludus_editor_reference_virtual_detector ludus_editor_reference_window_pane
            PROPERTIES LABELS "unit;editor;gpu" TIMEOUT "${editor_reference_case_timeout}" SKIP_RETURN_CODE 4
            ENVIRONMENT "${editor_test_environment}" RESOURCE_LOCK ludus_editor)
    endif()
    if(WIN32 AND LUDUS_EDITOR_RENDER_PREVIEW)
        set(dxil_hybrid "${CMAKE_CURRENT_BINARY_DIR}/dxil-hybrid")
        ludus_stage_dxil_hybrid_shadows("${dxil_hybrid}")
        ludus_compile_render_graph(TARGET ludus_editor_tests NAME editor_hybrid
            MANIFEST "${dxil_hybrid}/main.lushader.json" RUNTIME_PACKAGE)
        set(native_selection "${CMAKE_CURRENT_BINARY_DIR}/native-selection.lurgrt")
        set(stage_selection "${CMAKE_CURRENT_SOURCE_DIR}/tests/stage_native_selection.py")
        get_filename_component(hybrid_directory "${editor_hybrid_RUNTIME_PACKAGE}" DIRECTORY)
        add_custom_command(OUTPUT "${native_selection}"
            COMMAND "${CMAKE_COMMAND}" -E env "PYTHONPATH=${PROJECT_SOURCE_DIR}/scripts/python"
                "${Python3_EXECUTABLE}" "${stage_selection}" "${hybrid_directory}/package" "${native_selection}"
            DEPENDS "${editor_hybrid_RUNTIME_PACKAGE}" "${stage_selection}"
            VERBATIM)
        target_compile_definitions(ludus_editor_tests PRIVATE
            LUDUS_EDITOR_HYBRID_FIXTURE="${editor_hybrid_RUNTIME_PACKAGE}"
            LUDUS_EDITOR_NATIVE_SELECTION_FIXTURE="${native_selection}")
        target_sources(ludus_editor_tests PRIVATE tests/d3d12_viewport_tests.cpp "${native_selection}")
        ludus_attach_d3d12_agility(ludus_editor_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
        target_compile_definitions(ludus_editor_tests PRIVATE
            "LUDUS_EDITOR_RENDER_GRAPH_FIXTURE=\"${editor_renderer_static_RUNTIME_PACKAGE}\"")
        add_test(NAME ludus_editor_d3d12_viewport COMMAND ludus_editor_tests "[windows-native-viewport]")
        add_test(NAME ludus_editor_d3d12_high_dpi COMMAND ludus_editor_tests "[windows-native-viewport]")
        add_test(NAME ludus_editor_startup_sound COMMAND ludus_editor_tests "[startup-sound]")
        add_test(NAME ludus_editor_hosted_play
            COMMAND ludus_editor_tests "[play][viewport][gpu],[.play-native]")
        set_tests_properties(ludus_editor_d3d12_viewport ludus_editor_d3d12_high_dpi ludus_editor_hosted_play
            ludus_editor_startup_sound PROPERTIES
            LABELS "editor;windows;gpu" TIMEOUT 180 RESOURCE_LOCK ludus_editor
            ENVIRONMENT "QT_QPA_PLATFORM=windows;QSG_RHI_PREFER_SOFTWARE_RENDERER=1")
        set_property(TEST ludus_editor_d3d12_viewport APPEND PROPERTY ENVIRONMENT
            "LUDUS_VIEWPORT_DEBUG_SHOTS=${CMAKE_BINARY_DIR}/Testing/Temporary")
        set_property(TEST ludus_editor_d3d12_high_dpi APPEND PROPERTY ENVIRONMENT "QT_SCALE_FACTOR=1.5")
    endif()
    # Transitional, empty: batch CI runs the workflow definitions on main against
    # the develop candidate, and main's ci.yml still builds this target, which
    # 547148cf removed with SceneDocument. Delete it once a promotion carries the
    # current ci.yml to main (continuous-integration.md, batched integration).
    add_custom_target(ludus_editor_scene_tests)
endif()

if(EMSCRIPTEN)
    file(READ "${PROJECT_SOURCE_DIR}/config/editor_web_toolchain.json" editor_web_toolchain)
    string(JSON editor_qt_version GET "${editor_web_toolchain}" qt)
    find_package(Qt6 ${editor_qt_version} EXACT REQUIRED COMPONENTS CorePrivate)
    # Both editor_files.cpp and browser_host_folder.cpp use QtCore/private/qstdweb_p.h here.
    target_link_libraries(ludus_editor_content PRIVATE Qt6::CorePrivate)
    set_property(TARGET ludus_editor APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/browser/files.js"
        "${CMAKE_CURRENT_SOURCE_DIR}/browser/suspended_input.js" "${CMAKE_CURRENT_SOURCE_DIR}/browser/host_folder.js")
    set_target_properties(ludus_editor PROPERTIES
        QT_WASM_INITIAL_MEMORY ${ludus_editor_wasm_initial_memory_bytes}
        QT_WASM_MAXIMUM_MEMORY ${ludus_editor_wasm_maximum_memory_bytes})
    # host_folder.js suspends open() and rename() deep inside Qt and engine file code while a
    # folder file is read or a save reaches disk; the Asyncify buffer holds those call stacks.
    target_link_options(ludus_editor PRIVATE "-sASYNCIFY_STACK_SIZE=524288"
        "--js-library=${CMAKE_CURRENT_SOURCE_DIR}/browser/files.js"
        "--js-library=${CMAKE_CURRENT_SOURCE_DIR}/browser/suspended_input.js"
        "--js-library=${CMAKE_CURRENT_SOURCE_DIR}/browser/host_folder.js")
endif()

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    # Keep CPU conversion ownership/cancellation testable without the renderer or shader build.
    add_executable(ludus_texture_display_conversion_tests
        tests/texture_display_conversion_tests.cpp tests/texture_inspection_tests.cpp
        tests/viewport_frame_pump_tests.cpp
        src/internal/texture_inspection.h src/texture_inspection.cpp
        src/internal/viewport_frame_pump.h src/viewport_frame_pump.cpp)
    set_target_properties(ludus_texture_display_conversion_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_texture_display_conversion_tests PRIVATE src)
    target_compile_definitions(ludus_texture_display_conversion_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_texture_display_conversion_tests PRIVATE ludus_editor_texture_display Qt6::Widgets Qt6::Test
        Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationProfiling Catch2::Catch2)
    ludus_apply_project_defaults(ludus_texture_display_conversion_tests)
    ludus_enable_test_exceptions(ludus_texture_display_conversion_tests)
    add_test(NAME ludus_texture_display_conversion_tests COMMAND ludus_texture_display_conversion_tests)
    set_tests_properties(ludus_texture_display_conversion_tests PROPERTIES LABELS "unit;editor" TIMEOUT 30
        ENVIRONMENT "${editor_test_environment}")

    add_executable(ludus_render_graph_pipeline_tests tests/render_graph_pipeline_tests.cpp
        tests/render_graph_shader_entry_tests.cpp
        tests/render_graph_shader_cleanup_tests.cpp tests/render_graph_shader_usages_tests.cpp
        tests/render_graph_shader_explorer_tests.cpp)
    set_target_properties(ludus_render_graph_pipeline_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_render_graph_pipeline_tests PRIVATE src)
    target_compile_definitions(ludus_render_graph_pipeline_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        LUDUS_EDITOR_PROJECT_ROOT="${PROJECT_SOURCE_DIR}")
    target_link_libraries(ludus_render_graph_pipeline_tests PRIVATE
        ludus_editor_render_graph_model ludus_editor_render_graph_canvas ludus_editor_presentation
        ludus_editor_shader_api_resources
        Ludus::RenderGraphFormat Qt6::Core Qt6::Widgets Qt6::Test
        Ludus::FoundationContainers Ludus::FoundationMath Catch2::Catch2)
    ludus_apply_project_defaults(ludus_render_graph_pipeline_tests)
    ludus_enable_test_exceptions(ludus_render_graph_pipeline_tests)
    add_test(NAME ludus_render_graph_pipeline_tests COMMAND ludus_render_graph_pipeline_tests)
    set_tests_properties(ludus_render_graph_pipeline_tests PROPERTIES LABELS "editor;render-graph" TIMEOUT 30
        ENVIRONMENT "${editor_test_environment}")

    add_executable(ludus_shader_interface_tests tests/render_graph_shader_interface_tests.cpp)
    target_include_directories(ludus_shader_interface_tests PRIVATE src)
    target_compile_definitions(ludus_shader_interface_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        LUDUS_EDITOR_PROJECT_ROOT="${PROJECT_SOURCE_DIR}")
    target_link_libraries(ludus_shader_interface_tests PRIVATE ludus_editor_render_graph_model ludus_editor_shader_api_resources Qt6::Widgets Catch2::Catch2 Ludus::FoundationBase)
    ludus_apply_project_defaults(ludus_shader_interface_tests)
    ludus_enable_test_exceptions(ludus_shader_interface_tests)
    add_test(NAME ludus_shader_interface_tests COMMAND ludus_shader_interface_tests)
    set_tests_properties(ludus_shader_interface_tests PROPERTIES LABELS "editor;render-graph" TIMEOUT 30
        ENVIRONMENT "${editor_test_environment}")

    # Authoring uses the real workspace/document without requiring a viewport device.
    add_executable(ludus_render_graph_configuration_tests
        tests/render_graph_upscale_tests.cpp tests/render_graph_configuration_tests.cpp tests/render_graph_template_tests.cpp tests/render_graph_luminaire_coverage_tests.cpp tests/world_lighting_coverage_tests.cpp tests/render_graph_template_registry_tests.cpp tests/render_graph_quick_add_tests.cpp tests/render_graph_rename_tests.cpp tests/render_graph_selection_tests.cpp tests/render_graph_light_transport_tests.cpp tests/render_graph_scene_domains_tests.cpp tests/render_graph_configuration_rename_tests.cpp tests/render_graph_canvas_tests.cpp tests/render_graph_navigation_tests.cpp tests/render_graph_history_tests.cpp tests/render_graph_layout_tests.cpp tests/render_graph_minimap_tests.cpp tests/render_graph_execution_plan_tests.cpp tests/render_graph_comment_tests.cpp tests/render_graph_reroute_tests.cpp tests/render_graph_resource_inspection_tests.cpp tests/render_graph_canvas_feedback_tests.cpp tests/render_graph_new_input_tests.cpp tests/render_graph_diagnostic_tests.cpp tests/render_graph_diagnostic_navigation_tests.cpp
        tests/render_graph_availability_tests.cpp tests/new_render_graph_dialog_tests.cpp
        tests/render_graph_focused_wire_study_tests.cpp
        tests/render_graph_wire_replacement_tests.cpp
        # The workspace class and default graph compile here without the GPU preview; the
        # shared render-graph objects below are the same objects the editor links.
        src/internal/renderer_workspace.h src/renderer_workspace.cpp src/renderer_workspace_scene_domains.cpp
        src/renderer_workspace_world_data.cpp
        src/internal/render_graph_defaults.h src/render_graph_defaults.cpp
        tests/render_graph_shader_assistance_tests.cpp tests/render_graph_lusl_context_tests.cpp
        tests/render_graph_shader_target_tests.cpp
        tests/render_graph_source_view_tests.cpp tests/render_graph_preview_sources_tests.cpp
        tests/render_graph_json_references_tests.cpp
        tests/render_graph_provider_library_tests.cpp
        tests/render_graph_shader_navigation_tests.cpp)
    set_target_properties(ludus_render_graph_configuration_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_render_graph_configuration_tests PRIVATE src)
    target_compile_definitions(ludus_render_graph_configuration_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        LUDUS_EDITOR_PROJECT_ROOT="${PROJECT_SOURCE_DIR}"
        "LUDUS_TEST_PYTHON=\"${Python3_EXECUTABLE}\""
        "LUDUS_EDITOR_TEST_RENDER_GRAPH_HELPER=\"${editor_test_render_graph_helper}\"")
    # The workspace borrows viewport types, but this test never creates a device or
    # calls their compiled implementations. Keep those dependencies at the header boundary.
    # Thanks to Kitware, "cmake-generator-expressions(7)", COMPILE_ONLY, for the
    # compile-usage-only dependency mechanism:
    # https://cmake.org/cmake/help/v3.29/manual/cmake-generator-expressions.7.html#genex:COMPILE_ONLY
    target_link_libraries(ludus_render_graph_configuration_tests PRIVATE
        ludus_editor_render_graph_model ludus_editor_render_graph_canvas ludus_editor_render_graph_authoring
        ludus_editor_world_data ludus_editor_project_explorer
        ludus_editor_presentation ludus_editor_render_graph_resources ludus_editor_shader_api_resources
        ludus_editor_icon_resources Ludus::RenderGraphFormat ludus_editor_core ludus_editor_code
        Qt6::Widgets Qt6::Test Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationProfiling
        Catch2::Catch2
        "$<COMPILE_ONLY:Ludus::GraphicsRenderer>" "$<COMPILE_ONLY:Ludus::GameplayCamera>"
        "$<COMPILE_ONLY:Ludus::GraphicsSprites>"
        "$<COMPILE_ONLY:Ludus::ContentTerrain>" "$<COMPILE_ONLY:Ludus::Resources>" "$<COMPILE_ONLY:Ludus::GameplayTraversal>"
        "$<COMPILE_ONLY:Ludus::GameplayWeather>" "$<COMPILE_ONLY:Ludus::GameplayPlayableWorld>")
    ludus_apply_project_defaults(ludus_render_graph_configuration_tests)
    ludus_enable_test_exceptions(ludus_render_graph_configuration_tests)
    if(TARGET luslc)
        add_dependencies(ludus_render_graph_configuration_tests luslc)
    endif()
    # The combined canvas suite exceeds 180 s on macOS, including ASan; keep every case
    # under its existing hang deadline without accumulating all cases into that deadline.
    ludus_add_editor_test_shards(ludus_render_graph_configuration_tests "${graph_configuration_shard_count}"
        "${graph_configuration_timeout}" "editor;render-graph" --order decl "~[rw3]")
    add_test(NAME ludus_render_graph_bindings COMMAND ludus_render_graph_configuration_tests "[rw3]")
    set_tests_properties(ludus_render_graph_bindings PROPERTIES LABELS "editor;render-graph"
        TIMEOUT 60 ENVIRONMENT "${editor_test_environment}")
    if(LUDUS_SLANG_COMPILER AND LUDUS_SPIRV_CROSS AND (APPLE OR LUDUS_SPIRV_VALIDATOR))
        set(opaque_resolve_validator_arguments)
        if(LUDUS_SPIRV_VALIDATOR)
            list(APPEND opaque_resolve_validator_arguments --validator "${LUDUS_SPIRV_VALIDATOR}")
        endif()
        add_test(NAME ludus_editor_opaque_resolve_cook
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/cook_canvas_opaque_resolve.py"
                "$<TARGET_FILE:ludus_render_graph_configuration_tests>" "${PROJECT_SOURCE_DIR}/scripts/python"
                --helper "${editor_test_render_graph_helper}" --compiler "${LUDUS_SLANG_COMPILER}"
                --spirv-cross "${LUDUS_SPIRV_CROSS}"
                ${opaque_resolve_validator_arguments})
        set_tests_properties(ludus_editor_opaque_resolve_cook PROPERTIES LABELS "editor;render-graph"
            TIMEOUT "${graph_configuration_timeout}" ENVIRONMENT "${editor_test_environment}")
    endif()


    add_executable(ludus_render_graph_live_build_tests tests/render_graph_live_build_tests.cpp)
    set_target_properties(ludus_render_graph_live_build_tests PROPERTIES AUTOMOC ON)
    target_include_directories(ludus_render_graph_live_build_tests PRIVATE src)
    target_compile_definitions(ludus_render_graph_live_build_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
    target_link_libraries(ludus_render_graph_live_build_tests PRIVATE ludus_editor_render_graph_model Qt6::Core Qt6::Widgets Qt6::Test
        Ludus::FoundationContainers Ludus::FoundationMath Catch2::Catch2)
    ludus_apply_project_defaults(ludus_render_graph_live_build_tests)
    ludus_enable_test_exceptions(ludus_render_graph_live_build_tests)
    add_test(NAME ludus_render_graph_live_build_tests COMMAND ludus_render_graph_live_build_tests)
    set_tests_properties(ludus_render_graph_live_build_tests PROPERTIES LABELS "editor;shader" TIMEOUT 30
        ENVIRONMENT "${editor_test_environment}")

    # Crash diagnostics postprocessor: frozen-evidence decoding, allowlist, redaction and limits. Qt-free and
    # quick on every platform, although only the macOS Editor captures crashes today.
    add_executable(ludus_editor_crash_diagnostics_tests tests/crash_diagnostics_tests.cpp)
    target_include_directories(ludus_editor_crash_diagnostics_tests PRIVATE src)
    target_link_libraries(ludus_editor_crash_diagnostics_tests PRIVATE ludus_editor_crash_diagnostics
        Ludus::FoundationLogging Ludus::FoundationStrings Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_editor_crash_diagnostics_tests)
    ludus_enable_test_exceptions(ludus_editor_crash_diagnostics_tests)
    add_test(NAME ludus_editor_crash_diagnostics_tests COMMAND ludus_editor_crash_diagnostics_tests)
    set_tests_properties(ludus_editor_crash_diagnostics_tests PROPERTIES LABELS "unit;editor;crash" TIMEOUT 30)

    add_executable(ludus_editor_problem_report_tests tests/problem_report_tests.cpp)
    target_include_directories(ludus_editor_problem_report_tests PRIVATE src)
    target_compile_definitions(ludus_editor_problem_report_tests PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII
        "LUDUS_REPORT_TEST_PYTHON=\"${Python3_EXECUTABLE}\"")
    target_link_libraries(ludus_editor_problem_report_tests PRIVATE ludus_editor_problem_report ludus_editor_core
        Ludus::FoundationBase Ludus::FoundationContainers Qt6::Widgets Qt6::Network Qt6::Test Catch2::Catch2)
    ludus_apply_project_defaults(ludus_editor_problem_report_tests)
    ludus_enable_test_exceptions(ludus_editor_problem_report_tests)
    add_test(NAME ludus_editor_problem_report_tests COMMAND ludus_editor_problem_report_tests)
    set_tests_properties(ludus_editor_problem_report_tests PROPERTIES LABELS "unit;editor" TIMEOUT 120
        ENVIRONMENT "${editor_test_environment}")
    add_dependencies(ludus_editor_tests ludus_editor_problem_report_tests)

    # Editor-private curve/surface adapter tests (curves and surfaces G5). The
    # adapters are Qt-free logic, so these run headless without a GPU/compositor.
    add_executable(ludus_editor_geometry_tests
        tests/geometry_document_tests.cpp tests/geometry_preview_tests.cpp)
    target_include_directories(ludus_editor_geometry_tests PRIVATE src)
    target_link_libraries(ludus_editor_geometry_tests PRIVATE
        ludus_editor_geometry_model Ludus::GeometryContent Ludus::GeometryFormat Ludus::FoundationGeometry
        Ludus::Content Ludus::FoundationContainers Ludus::FoundationMath Catch2::Catch2WithMain)
    target_compile_options(ludus_editor_geometry_tests PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    ludus_apply_project_defaults(ludus_editor_geometry_tests)
    ludus_enable_test_exceptions(ludus_editor_geometry_tests)
    add_test(NAME ludus_editor_geometry_tests COMMAND ludus_editor_geometry_tests)
    set_tests_properties(ludus_editor_geometry_tests PROPERTIES LABELS "editor;geometry" TIMEOUT 60
        ENVIRONMENT "${editor_test_environment}")
endif()

# Keep the established editor test build entry point complete as suites move into
# separate executables. Trusted batch workflows build this target before running
# the editor CTest label, including during the promotion of newer workflow code.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/EditorTestDependencies.cmake")
ludus_complete_editor_test_target(ludus_editor_tests)

if(TARGET ludus_render_graph_configuration_tests)
    target_sources(ludus_render_graph_configuration_tests PRIVATE tests/render_graph_resolution_tests.cpp
        tests/render_graph_options_tests.cpp tests/render_graph_recovery_tests.cpp
        tests/render_graph_script_document_tests.cpp tests/render_script_session_tests.cpp
        tests/render_script_worker_tests.cpp tests/render_script_controller_tests.cpp
        tests/render_script_workspace_tests.cpp tests/render_script_fixture.h
        tests/render_logic_document_tests.cpp tests/render_logic_controller_tests.cpp
        tests/render_logic_workspace_tests.cpp tests/render_logic_fixture.h tests/render_dialog_fixture.h
        tests/render_result_dialog_tests.cpp)
    if(TARGET ludus_render_script_worker)
        add_dependencies(ludus_render_graph_configuration_tests ludus_render_script_worker)
    endif()
    # Resource inspection bridges metadata to the existing viewer; authoring tests need no device.
    target_sources(ludus_render_graph_configuration_tests PRIVATE src/renderer_workspace_resources.cpp)
endif()

# Precompiled Qt Core and standard headers; see cmake/EditorPrecompiledHeaders.cmake.
# The Qt-free geometry model has no Qt include directories, so it compiles
# without the Qt Core precompiled header.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/EditorPrecompiledHeaders.cmake")
set(editor_precompiled_header_objects ${editor_application_objects})
list(REMOVE_ITEM editor_precompiled_header_objects ludus_editor_geometry_model)
ludus_editor_apply_precompiled_headers(
    ludus_editor_core
    ludus_editor_code
    ludus_editor_viewport_trace
    ${editor_precompiled_header_objects}
    ludus_editor_texture_display
    ludus_editor_crash_reporting
    ludus_editor_test_main
    ludus_editor
    ludus_code_editor_tests
    ludus_project_explorer_tests
    ludus_editor_browser_content_tests
    ludus_editor_tests
    ludus_render_graph_pipeline_tests
    ludus_shader_interface_tests
    ludus_render_graph_configuration_tests
    ludus_render_graph_live_build_tests
    ludus_texture_display_conversion_tests
)

# Every editor test executable links the one compiled Catch2 entry point.
foreach(target IN ITEMS ludus_animation_editor_tests ludus_document_well_tests ludus_editor_accessibility_tests ludus_code_editor_tests
        ludus_editor_browser_content_tests ludus_project_explorer_tests ludus_editor_tests
        ludus_texture_display_conversion_tests ludus_render_graph_pipeline_tests ludus_shader_interface_tests
        ludus_render_graph_configuration_tests ludus_render_graph_live_build_tests)
    if(TARGET ${target})
        target_link_libraries(${target} PRIVATE ludus_editor_test_main)
    endif()
endforeach()
