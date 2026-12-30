cmake_minimum_required(VERSION 3.29)
project(LudusRendererConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Ludus CONFIG REQUIRED COMPONENTS Resources GraphicsRenderer GraphicsText Ui UiRender UiText FoundationTime)
if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    enable_testing()
    add_subdirectory(../light_transformer light-transformer)
    add_subdirectory(../lusl_layout lusl-layout)
    # The renderer_composite recipe fixture bound by its generated slots (LUSL L5d wave 2).
    add_subdirectory(../composite_recipe composite-recipe)
    add_subdirectory(../masked_prepass masked-prepass)
endif()

# A World's cooked scene with painted foliage, natively and in the browser.
add_subdirectory(../cooked_foliage cooked-foliage)

add_executable(ludus_sdk_renderer_consumer ../renderer.cpp)
target_link_libraries(ludus_sdk_renderer_consumer PRIVATE Ludus::Resources Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_renderer_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_consumer SHADERS renderer_flat)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_renderer_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_renderer_consumer PROPERTIES OUTPUT_NAME renderer SUFFIX ".js")
    configure_file(../renderer.html renderer.html COPYONLY)
endif()
add_executable(ludus_sdk_renderer_views_consumer ../renderer_views.cpp)
target_link_libraries(ludus_sdk_renderer_views_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_renderer_views_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_views_consumer SHADERS renderer_flat)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_views_consumer SHADERS renderer_composite)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_renderer_views_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_renderer_views_consumer PROPERTIES OUTPUT_NAME renderer-views SUFFIX ".js")
    configure_file(../renderer-views.html renderer-views.html COPYONLY)
endif()

add_executable(ludus_sdk_renderer_overlays_consumer ../renderer_overlays.cpp ../overlay_reuse.cpp)
target_link_libraries(ludus_sdk_renderer_overlays_consumer PRIVATE Ludus::GraphicsText Ludus::FoundationTime)
target_compile_options(ludus_sdk_renderer_overlays_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_overlays_consumer SHADERS
    renderer_flat renderer_composite renderer_overlay)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_renderer_overlays_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_renderer_overlays_consumer PROPERTIES OUTPUT_NAME renderer-overlays SUFFIX ".js")
    configure_file(../renderer-overlays.html renderer-overlays.html COPYONLY)
endif()

# U1 clip/hit qualification: Ui paint through UiRender, compared with routed presses per pixel.
add_executable(ludus_sdk_ui_render_consumer ../ui_render.cpp ../ui_hard_mask.cpp)
target_link_libraries(ludus_sdk_ui_render_consumer PRIVATE Ludus::UiRender Ludus::FoundationTime)
target_compile_options(ludus_sdk_ui_render_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_ui_render_consumer SHADERS renderer_overlay)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_ui_render_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_ui_render_consumer PROPERTIES OUTPUT_NAME ui-render SUFFIX ".js")
    configure_file(../ui-render.html ui-render.html COPYONLY)
endif()

# U1 text qualification: labels on Ui elements drawn through UiText inside UiRender's scissored runs.
add_executable(ludus_sdk_ui_text_consumer ../ui_text.cpp ../ui_filter_footprint.cpp ../ui_phase_sweep.cpp)
target_link_libraries(ludus_sdk_ui_text_consumer PRIVATE Ludus::UiText Ludus::FoundationTime)
target_compile_options(ludus_sdk_ui_text_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_ui_text_consumer SHADERS renderer_overlay)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_ui_text_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_ui_text_consumer PROPERTIES OUTPUT_NAME ui-text SUFFIX ".js")
    configure_file(../ui-text.html ui-text.html COPYONLY)
else()
    # Native labels are shaped from the packaged fixture font through LabelCache.
    find_package(Ludus CONFIG REQUIRED COMPONENTS Text FoundationFilesystem)
    target_link_libraries(ludus_sdk_ui_text_consumer PRIVATE Ludus::FoundationFilesystem)
    target_compile_definitions(ludus_sdk_ui_text_consumer PRIVATE
        LUDUS_UI_TEXT_FONT_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/text/tests/fixtures")
endif()

add_executable(ludus_sdk_renderer_materials_consumer ../renderer_materials.cpp)
target_link_libraries(ludus_sdk_renderer_materials_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_renderer_materials_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_materials_consumer SHADERS
    renderer_flat renderer_composite renderer_material)
ludus_compile_shader(TARGET ludus_sdk_renderer_materials_consumer NAME l3_layout RASTER
    SOURCE ../l3_layout.slang VERTEX vertexMain FRAGMENT fragmentMain)
ludus_cook_texture(TARGET ludus_sdk_renderer_materials_consumer NAME l3_color SOURCE ../l3-color.texture.json)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_renderer_materials_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_renderer_materials_consumer PROPERTIES OUTPUT_NAME renderer-materials SUFFIX ".js")
    configure_file(../renderer-materials.html renderer-materials.html COPYONLY)
endif()

add_executable(ludus_sdk_renderer_lighting_consumer ../renderer_lighting.cpp)
target_link_libraries(ludus_sdk_renderer_lighting_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_renderer_lighting_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_lighting_consumer SHADERS
    renderer_flat renderer_composite renderer_lit renderer_shadow renderer_output)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_lighting_consumer SHADERS renderer_lit_shadow)
ludus_cook_texture(TARGET ludus_sdk_renderer_lighting_consumer NAME l4_bake SOURCE ../l4-bake.texture.json)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_renderer_lighting_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_renderer_lighting_consumer PROPERTIES OUTPUT_NAME renderer-lighting SUFFIX ".js")
    configure_file(../renderer-lighting.html renderer-lighting.html COPYONLY)
endif()

add_executable(ludus_sdk_renderer_scaling_consumer ../renderer_scaling.cpp)
target_link_libraries(ludus_sdk_renderer_scaling_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_renderer_scaling_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_scaling_consumer SHADERS
    renderer_flat renderer_composite renderer_clustered renderer_shadow renderer_output)
ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_scaling_consumer SHADERS renderer_clustered_shadow)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_renderer_scaling_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_renderer_scaling_consumer PROPERTIES OUTPUT_NAME renderer-scaling SUFFIX ".js")
    configure_file(../renderer-scaling.html renderer-scaling.html COPYONLY)
endif()

if(NOT EMSCRIPTEN AND LUDUS_SPIRV_CROSS)
    find_package(Ludus CONFIG REQUIRED COMPONENTS FoundationFilesystem)
    add_executable(ludus_sdk_reference_capture ../reference_capture.cpp)
    target_link_libraries(ludus_sdk_reference_capture PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem Ludus::FoundationTime)
    target_compile_options(ludus_sdk_reference_capture PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_reference_capture SHADERS
        renderer_flat renderer_composite renderer_lit renderer_shadow renderer_output)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_reference_capture SHADERS renderer_lit_shadow)
    ludus_compile_ray_queries(TARGET ludus_sdk_reference_capture NAME ray_query)
    add_executable(ludus_sdk_reference_path_trace ../reference_path_trace.cpp)
    target_link_libraries(ludus_sdk_reference_path_trace PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
    target_compile_options(ludus_sdk_reference_path_trace PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_reference_path_trace SHADERS
        renderer_flat renderer_composite renderer_lit renderer_shadow renderer_output)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_reference_path_trace SHADERS renderer_lit_shadow)
    ludus_compile_ray_queries(TARGET ludus_sdk_reference_path_trace NAME ray_query)
endif()

# Build the real offline scene consumer through the same installed-SDK boundary.
if(NOT EMSCRIPTEN AND LUDUS_SPIRV_CROSS)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../examples/reference-scene" reference-scene)
endif()

# Build the character demo from the copy and character documents the SDK installs.
if(NOT EMSCRIPTEN)
    get_filename_component(ludus_share "${Ludus_SDK_MANIFEST}" DIRECTORY)
    add_subdirectory("${ludus_share}/examples/character-demo" character-demo)
endif()

if(APPLE AND NOT EMSCRIPTEN)
    add_subdirectory(../mesh_shadow mesh-shadow)
endif()

# Installed authored/HDR declarations and recipe dependencies must compile together.
if(NOT EMSCRIPTEN)
    add_executable(ludus_sdk_renderer_authored_consumer ../renderer_authored.cpp)
    target_link_libraries(ludus_sdk_renderer_authored_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime
        Ludus::Content Ludus::Resources)
    target_compile_options(ludus_sdk_renderer_authored_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_renderer_authored_consumer SHADERS
        renderer_flat renderer_composite renderer_output renderer_shadow renderer_authored renderer_authored_shadow
        renderer_clustered_clear_coat_trial renderer_clustered_authored_shadow)
endif()

# RG3: the installed render-graph helper cooks offscreen graphs into compiled headers and their
# `.lurgrt` runtime generations, here for this platform's only native or browser target: the opaque
# static graph, the masked graph with per-draw uniforms and a native blended graph. The consumer activates each
# generation twice and requires byte-identical exported pixels (render_graph_runtime.cpp). The scene_domains graph
# declares its receivers and then runs the World edits of scene_lifecycle.h without preparing another generation.
if(EMSCRIPTEN)
    set(RG2_TEST_PROFILES "[\"wgsl\"]")
elseif(APPLE)
    set(RG2_TEST_PROFILES "[\"metal\"]")
else()
    set(RG2_TEST_PROFILES "[\"spirv\"]")
endif()
set(rg3_embedded "${CMAKE_CURRENT_BINARY_DIR}/rg3-embedded")
file(MAKE_DIRECTORY "${rg3_embedded}")
function(embed_runtime_package target rg3_name)
    string(TOUPPER "${rg3_name}" rg3_constant)
    add_custom_command(OUTPUT "${rg3_embedded}/${rg3_name}_package.h"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${${rg3_name}_RUNTIME_PACKAGE}"
            "-DOUTPUT=${rg3_embedded}/${rg3_name}_package.h" -DNAME=${rg3_constant}_PACKAGE
            -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
        DEPENDS "${${rg3_name}_RUNTIME_PACKAGE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
        VERBATIM)
    target_sources(${target} PRIVATE "${rg3_embedded}/${rg3_name}_package.h")
endfunction()

if(NOT EMSCRIPTEN)
    # The installed scene helper uses hardware ray tracing, supported only by native Metal/Vulkan.
    # Browser qualification uses the portable offscreen runtime graphs below.
    add_executable(ludus_sdk_scene_shader_contract_consumer ../scene_shader_contract.cpp)
    target_link_libraries(ludus_sdk_scene_shader_contract_consumer PRIVATE Ludus::GraphicsRenderer)
    target_compile_options(ludus_sdk_scene_shader_contract_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    set(scene_ray_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/scene_ray")
    set(scene_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/scene_ray")
    file(COPY "${scene_ray_source}/" DESTINATION "${scene_ray_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${scene_ray_source}/main.lushader.json.in" "${scene_ray_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_scene_ray
        MANIFEST "${scene_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
    embed_runtime_package(ludus_sdk_scene_shader_contract_consumer rg2_scene_ray)
    add_test(NAME ludus_sdk_scene_shader_contract COMMAND ludus_sdk_scene_shader_contract_consumer)
    target_include_directories(ludus_sdk_scene_shader_contract_consumer PRIVATE "${rg3_embedded}")
    # A scene compute pass (ComputePipeline with a Scene input) through the installed helper.
    set(scene_compute_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/scene_compute")
    set(scene_compute_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/scene_compute")
    file(COPY "${scene_compute_source}/" DESTINATION "${scene_compute_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${scene_compute_source}/main.lushader.json.in" "${scene_compute_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_scene_compute
        MANIFEST "${scene_compute_staged}/main.lushader.json" RUNTIME_PACKAGE)
    # A triangle-loop scene compute pass that calls FindVisibleLineIntervals through the installed helper.
    set(line_visibility_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/line_visibility")
    set(line_visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/line_visibility")
    file(COPY "${line_visibility_source}/" DESTINATION "${line_visibility_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${line_visibility_source}/main.lushader.json.in" "${line_visibility_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_line_visibility_loop
        MANIFEST "${line_visibility_staged}/main.lushader.json" CONFIGURATION Loop RUNTIME_PACKAGE)
    # Scene query interface v2 (scene_query.slang) cooks against the installed scene helper.
    set(scene_query_v2_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/scene_query_v2")
    set(scene_query_v2_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/scene_query_v2")
    file(COPY "${scene_query_v2_source}/" DESTINATION "${scene_query_v2_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${scene_query_v2_source}/main.lushader.json.in" "${scene_query_v2_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_scene_query_v2
        MANIFEST "${scene_query_v2_staged}/main.lushader.json" CONFIGURATION Bvh RUNTIME_PACKAGE)
    # One path tracer over triangles, analytic surfaces, voxels and distance fields (issues 3684 and 3686), cooked with
    # the triangle BVH and with the full scan. Only scene_query_providers differs between the two packages.
    set(mixed_query_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/mixed_query")
    set(mixed_query_providers_bvh "[\"TriangleBvh\", \"Analytic\", \"Voxel\", \"Field\"]")
    set(mixed_query_providers_scan "[\"TriangleScan\", \"Analytic\"]")
    foreach(mixed_query_variant IN ITEMS bvh scan)
        set(mixed_query_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/mixed_query_${mixed_query_variant}")
        file(COPY "${mixed_query_source}/" DESTINATION "${mixed_query_staged}" PATTERN "*.in" EXCLUDE)
        file(READ "${mixed_query_source}/main.lushader.json.in" mixed_query_manifest)
        string(CONFIGURE "${mixed_query_manifest}" mixed_query_manifest @ONLY)
        string(JSON mixed_query_techniques LENGTH "${mixed_query_manifest}" techniques)
        math(EXPR mixed_query_technique "${mixed_query_techniques} - 1")
        string(JSON mixed_query_manifest SET "${mixed_query_manifest}" techniques ${mixed_query_technique}
            scene_interface scene_query_providers "${mixed_query_providers_${mixed_query_variant}}")
        file(CONFIGURE OUTPUT "${mixed_query_staged}/main.lushader.json" CONTENT "${mixed_query_manifest}\n" @ONLY)
        ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer
            NAME rg2_mixed_query_${mixed_query_variant} MANIFEST "${mixed_query_staged}/main.lushader.json"
            RUNTIME_PACKAGE)
    endforeach()
    # The installed virtual detector template (issue 3689) cooks unchanged against the installed scene helper.
    set(virtual_detector_source "${Ludus_DIR}/render_graph/templates/virtual_detector")
    set(virtual_detector_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/virtual_detector")
    file(COPY "${virtual_detector_source}/" DESTINATION "${virtual_detector_staged}" PATTERN "*.in" EXCLUDE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "${RG2_TEST_PROFILES}")
    configure_file("${virtual_detector_source}/main.lushader.json.in" "${virtual_detector_staged}/main.lushader.json"
        @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_virtual_detector
        MANIFEST "${virtual_detector_staged}/main.lushader.json" RUNTIME_PACKAGE)
    # Shared primary interactions between hybrid visibility and ray-only path tracing (issue 3687).
    set(shared_primary_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/shared_primary")
    foreach(shared_primary_route IN ITEMS ray_only hybrid)
        set(shared_primary_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/shared_primary_${shared_primary_route}")
        file(COPY "${shared_primary_source}/main_shaders/" DESTINATION "${shared_primary_staged}/main_shaders")
        file(COPY_FILE "${shared_primary_source}/${shared_primary_route}.lurender.json"
            "${shared_primary_staged}/main.lurender.json" ONLY_IF_DIFFERENT)
        file(READ "${shared_primary_source}/${shared_primary_route}.lushader.json.in" shared_primary_manifest)
        string(CONFIGURE "${shared_primary_manifest}" shared_primary_manifest @ONLY)
        file(CONFIGURE OUTPUT "${shared_primary_staged}/main.lushader.json"
            CONTENT "${shared_primary_manifest}\n" @ONLY)
        ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer
            NAME rg2_shared_primary_${shared_primary_route}
            MANIFEST "${shared_primary_staged}/main.lushader.json"
            RUNTIME_PACKAGE)
    endforeach()
    # Checked diffraction edges (scene_edge_hit.slang) cook against the installed scene helper.
    set(edge_hit_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/edge_hit")
    set(edge_hit_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/edge_hit")
    file(COPY "${edge_hit_source}/" DESTINATION "${edge_hit_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${edge_hit_source}/main.lushader.json.in" "${edge_hit_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_edge_hit
        MANIFEST "${edge_hit_staged}/main.lushader.json" CONFIGURATION Bvh RUNTIME_PACKAGE)
    # Edge visibility (scene_edge_visibility.slang) cooks against the installed scene helper, by position in Slang and by
    # name in LUSL.
    set(edge_visibility_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/edge_visibility")
    set(edge_visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/edge_visibility")
    file(COPY "${edge_visibility_source}/" DESTINATION "${edge_visibility_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${edge_visibility_source}/main.lushader.json.in" "${edge_visibility_staged}/main.lushader.json"
        @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_edge_visibility
        MANIFEST "${edge_visibility_staged}/main.lushader.json" CONFIGURATION Bvh RUNTIME_PACKAGE)
    # Single-slit visibility fix and UTD legs (issue 3943): run the installed luslc quick fix on raw_named.lusl,
    # require byte equality with handwritten_named.lusl, and cook against the installed scene helper.
    set(single_slit_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/single_slit_visibility")
    set(single_slit_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/single_slit_visibility")
    file(COPY "${single_slit_source}/" DESTINATION "${single_slit_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${single_slit_source}/main.lushader.json.in" "${single_slit_staged}/main.lushader.json" @ONLY)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    get_filename_component(single_slit_sdk_luslc "${Ludus_DIR}/../../../bin/luslc${CMAKE_EXECUTABLE_SUFFIX}" ABSOLUTE)
    set(single_slit_fixed "${single_slit_staged}/main_shaders/fixed_named.lusl")
    add_custom_command(
        OUTPUT "${single_slit_fixed}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/python/apply_visibility_fix.py"
                --luslc "${single_slit_sdk_luslc}"
                --sdk-shaders "${Ludus_DIR}/shaders"
                --include "${single_slit_source}/main_shaders/single_slit_cases.luslh"
                --include "${single_slit_source}/main_shaders/direct_record.luslh"
                --resources-header "${single_slit_source}/fix_resources.luslh"
                --input "${single_slit_source}/main_shaders/raw_named.lusl"
                --output "${single_slit_fixed}"
                --compare-handwritten "${single_slit_source}/main_shaders/handwritten_named.lusl"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/python/apply_visibility_fix.py"
                "${single_slit_source}/main_shaders/raw_named.lusl"
                "${single_slit_source}/main_shaders/handwritten_named.lusl"
                "${single_slit_source}/main_shaders/single_slit_cases.luslh"
                "${single_slit_source}/main_shaders/direct_record.luslh"
                "${single_slit_source}/fix_resources.luslh"
                "${single_slit_sdk_luslc}"
        COMMENT "Applying installed SDK LUSL0561 quick fix to single-slit visibility shader"
        VERBATIM)
    add_custom_target(ludus_sdk_single_slit_fix DEPENDS "${single_slit_fixed}")
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_single_slit_visibility
        MANIFEST "${single_slit_staged}/main.lushader.json" CONFIGURATION Bvh RUNTIME_PACKAGE)
    add_dependencies(ludus_sdk_scene_shader_contract_consumer ludus_sdk_single_slit_fix)
    # Typed LUSL query providers (issue 3683) resolved through the installed helper: the slot default
    # and an explicit public-option choice each lower into a generated entry with a Custom traversal.
    set(query_providers_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/query_providers")
    set(query_providers_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/query_providers")
    file(COPY "${query_providers_source}/" DESTINATION "${query_providers_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${query_providers_source}/main.lushader.json.in" "${query_providers_staged}/main.lushader.json" @ONLY)
    foreach(configuration IN ITEMS ProviderDefault ProviderBvh)
        string(TOLOWER "${configuration}" configuration_suffix)
        ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer
            NAME rg2_query_providers_${configuration_suffix} MANIFEST "${query_providers_staged}/main.lushader.json"
            CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
    endforeach()
    # The installed salesin-jarosz-lines template (point-line PL2), cooked as a project would copy it:
    # four triangle-loop scene compute passes through the installed helper, with no native ray profile.
    set(point_line_source "${Ludus_DIR}/render_graph/templates/salesin_jarosz_lines")
    set(point_line_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/salesin_jarosz_lines")
    file(COPY "${point_line_source}/" DESTINATION "${point_line_staged}" PATTERN "*.in" EXCLUDE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "${RG2_TEST_PROFILES}")
    configure_file("${point_line_source}/main.lushader.json.in" "${point_line_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_scene_shader_contract_consumer NAME rg2_salesin_jarosz_lines
        MANIFEST "${point_line_staged}/main.lushader.json" RUNTIME_PACKAGE)
endif()

add_executable(ludus_sdk_render_graph_runtime_consumer ../render_graph_runtime.cpp)
target_link_libraries(ludus_sdk_render_graph_runtime_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_render_graph_runtime_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_render_graph_runtime_consumer SHADERS renderer_composite)
set(rg3_fixtures offscreen masked_color)
if(NOT EMSCRIPTEN)
    list(APPEND rg3_fixtures transparent scene_domains)
endif()
foreach(rg3_fixture IN LISTS rg3_fixtures)
    if(rg3_fixture STREQUAL "offscreen")
        set(rg3_name rg3_runtime)
    elseif(rg3_fixture STREQUAL "transparent" OR rg3_fixture STREQUAL "scene_domains")
        set(rg3_name "rg3_${rg3_fixture}")
    else()
        set(rg3_name rg3_masked)
    endif()
    set(rg3_input "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/${rg3_fixture}")
    set(rg3_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/${rg3_fixture}")
    file(COPY "${rg3_input}/" DESTINATION "${rg3_staged}" PATTERN "*.in" EXCLUDE)
    if(rg3_fixture STREQUAL "transparent" OR rg3_fixture STREQUAL "scene_domains")
        file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/offscreen/main_shaders" DESTINATION "${rg3_staged}")
    endif()
    if(rg3_fixture STREQUAL "masked_color")
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../rg2/masked_coverage.slang"
            "${rg3_staged}/main_shaders/coverage.slang" COPYONLY)
    endif()
    configure_file("${rg3_input}/main.lushader.json.in" "${rg3_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_render_graph_runtime_consumer NAME ${rg3_name}
        MANIFEST "${rg3_staged}/main.lushader.json" RUNTIME_PACKAGE)
    embed_runtime_package(ludus_sdk_render_graph_runtime_consumer "${rg3_name}")
endforeach()
target_include_directories(ludus_sdk_render_graph_runtime_consumer PRIVATE "${rg3_embedded}")
if(EMSCRIPTEN)
    # Keep the browser's default 64 KiB stack, which RenderGraphActivation must fit, and report an
    # overflow at the offending frame instead of letting it corrupt the allocator's static state.
    target_link_options(ludus_sdk_render_graph_runtime_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
        -sSTACK_OVERFLOW_CHECK=2)
    set_target_properties(ludus_sdk_render_graph_runtime_consumer PROPERTIES OUTPUT_NAME render-graph-runtime SUFFIX ".js")
    configure_file(../render-graph-runtime.html render-graph-runtime.html COPYONLY)
endif()

if(EMSCRIPTEN)
    add_executable(ludus_sdk_render_graph_browser_configurations ../render_graph_browser_configurations.cpp)
    target_link_libraries(ludus_sdk_render_graph_browser_configurations PRIVATE Ludus::GraphicsRenderer)
    target_compile_options(ludus_sdk_render_graph_browser_configurations PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    target_link_options(ludus_sdk_render_graph_browser_configurations PRIVATE
        -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1 -sSTACK_OVERFLOW_CHECK=2)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_render_graph_browser_configurations
        SHADERS renderer_composite renderer_flat)
    set(portable_input "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/browser_fallback")
    set(portable_reordered "${CMAKE_CURRENT_BINARY_DIR}/portable-graph-reordered")
    file(GLOB_RECURSE portable_sources CONFIGURE_DEPENDS LIST_DIRECTORIES false RELATIVE "${portable_input}"
        "${portable_input}/*")
    foreach(source IN LISTS portable_sources)
        if(NOT source STREQUAL "main.lurender.json")
            configure_file("${portable_input}/${source}" "${portable_reordered}/${source}" COPYONLY)
        endif()
    endforeach()
    # The second cook reverses source declaration order while preserving the explicit SDK preference.
    set(portable_source "${portable_input}/main.lurender.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${portable_source}")
    file(READ "${portable_source}" original_graph)
    set(reordered_graph "${original_graph}")
    string(JSON count LENGTH "${original_graph}" configurations)
    math(EXPR last "${count} - 1")
    foreach(index RANGE 0 ${last})
        math(EXPR original_index "${last} - ${index}")
        string(JSON configuration GET "${original_graph}" configurations ${original_index})
        string(JSON reordered_graph SET "${reordered_graph}" configurations ${index} "${configuration}")
    endforeach()
    file(CONFIGURE OUTPUT "${portable_reordered}/main.lurender.json" CONTENT "${reordered_graph}
" @ONLY)

    set(portable_embedded "${CMAKE_CURRENT_BINARY_DIR}/portable-graph-embedded")
    file(MAKE_DIRECTORY "${portable_embedded}")
    foreach(layout IN ITEMS original reordered)
        if(layout STREQUAL "original")
            set(input "${portable_input}")
            set(name portable_graph)
        else()
            set(input "${portable_reordered}")
            set(name portable_graph_reordered)
        endif()
        ludus_compile_render_graph(TARGET ludus_sdk_render_graph_browser_configurations NAME ${name}
            MANIFEST "${input}/main.lushader.json" CONFIGURATION Compute RUNTIME_PACKAGE
            RUNTIME_FALLBACKS Hdr16 Linear8)
        foreach(configuration IN ITEMS Compute Hdr16 Linear8)
            if(configuration STREQUAL "Compute")
                set(package "${${name}_RUNTIME_PACKAGE}")
            else()
                set(package "${${name}_${configuration}_RUNTIME_PACKAGE}")
            endif()
            string(TOLOWER "${layout}_${configuration}_package" suffix)
            string(TOUPPER "portable_${suffix}" constant)
            set(header "${portable_embedded}/portable_${suffix}.h")
            add_custom_command(OUTPUT "${header}"
                COMMAND "${CMAKE_COMMAND}" "-DINPUT=${package}" "-DOUTPUT=${header}" "-DNAME=${constant}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
                DEPENDS "${package}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
                VERBATIM)
            target_sources(ludus_sdk_render_graph_browser_configurations PRIVATE "${header}")
        endforeach()
    endforeach()
    target_include_directories(ludus_sdk_render_graph_browser_configurations PRIVATE "${portable_embedded}")
    set_target_properties(ludus_sdk_render_graph_browser_configurations PROPERTIES
        OUTPUT_NAME render-graph-browser-configurations SUFFIX ".js")
    configure_file(../render-graph-browser-configurations.html render-graph-browser-configurations.html COPYONLY)
endif()

# RG4: exact-descriptor transient pooling evidence. The consumer rewrites the embedded offscreen
# generation into its scratch workload, compares serial-control and pooled exports byte for byte,
# and logs allocation counts, RHI telemetry bytes and CPU p50/p95 times (render_graph_pooling.cpp).
add_executable(ludus_sdk_render_graph_pooling_consumer ../render_graph_pooling.cpp "${rg3_embedded}/rg3_runtime_package.h")
target_link_libraries(ludus_sdk_render_graph_pooling_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_render_graph_pooling_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_include_directories(ludus_sdk_render_graph_pooling_consumer PRIVATE "${rg3_embedded}")
ludus_compile_renderer_shaders(TARGET ludus_sdk_render_graph_pooling_consumer SHADERS renderer_composite)
if(EMSCRIPTEN)
    # As above: report a stack overflow instead of corrupting the allocator's static state.
    target_link_options(ludus_sdk_render_graph_pooling_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
        -sSTACK_OVERFLOW_CHECK=2)
    set_target_properties(ludus_sdk_render_graph_pooling_consumer PROPERTIES OUTPUT_NAME render-graph-pooling SUFFIX ".js")
    configure_file(../render-graph-pooling.html render-graph-pooling.html COPYONLY)
endif()

# One saved viewport-relative document, cooked by the installed helper and carried inside the
# standalone Metal consumer. The native World acceptance opens these same editable project inputs.
if(APPLE AND NOT EMSCRIPTEN)
    set(bilinear_project "${CMAKE_CURRENT_BINARY_DIR}/bilinear-project/graphs/Main")
    set(bilinear_base "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/offscreen")
    foreach(file rasterize.lurender.json main_shaders/color.slang main_shaders/depth.slang main_shaders/geometry.slang)
        configure_file("${bilinear_base}/${file}" "${bilinear_project}/${file}" COPYONLY)
    endforeach()
    # The Mac editor's compiled interface carries both target vertex layouts.
    block()
        set(RG2_TEST_PROFILES "[\"metal\", \"wgsl\"]")
        configure_file("${bilinear_base}/main.lushader.json.in" "${bilinear_project}/main.lushader.json" @ONLY)
    endblock()
    configure_file(../rg2/authored_bilinear/main.lurender.json "${bilinear_project}/main.lurender.json" COPYONLY)
    add_executable(ludus_sdk_authored_pooling ../authored_pooling.cpp)
    target_link_libraries(ludus_sdk_authored_pooling PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
    target_compile_options(ludus_sdk_authored_pooling PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_authored_pooling SHADERS renderer_composite)
    ludus_compile_render_graph(TARGET ludus_sdk_authored_pooling NAME authored_bilinear
        MANIFEST "${bilinear_project}/main.lushader.json" RUNTIME_PACKAGE)
    add_custom_command(OUTPUT "${rg3_embedded}/authored_bilinear_bytes.h"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${authored_bilinear_RUNTIME_PACKAGE}"
            "-DOUTPUT=${rg3_embedded}/authored_bilinear_bytes.h" -DNAME=AUTHORED_BILINEAR
            -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
        DEPENDS "${authored_bilinear_RUNTIME_PACKAGE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake" VERBATIM)
    target_sources(ludus_sdk_authored_pooling PRIVATE "${rg3_embedded}/authored_bilinear_bytes.h")
    target_include_directories(ludus_sdk_authored_pooling PRIVATE "${rg3_embedded}")
    set_target_properties(ludus_sdk_authored_pooling PROPERTIES INSTALL_RPATH "@executable_path/../lib")
    ludus_install_denoiser_runtime(TARGET ludus_sdk_authored_pooling DESTINATION lib COMPONENT AuthoredPooling)
    install(TARGETS ludus_sdk_authored_pooling RUNTIME DESTINATION bin COMPONENT AuthoredPooling)
    add_test(NAME ludus_sdk_authored_pooling COMMAND ludus_sdk_authored_pooling)

    # RG4b pass merging: the merge pair and its sampled-read control, cooked by the installed helper and
    # carried inside a packaged app that compares Direct, the serial control and the merged candidate and
    # logs groups, boundaries, planned bytes and paired GPU times (render_graph_merging.cpp).
    add_executable(ludus_sdk_render_graph_merging ../render_graph_merging.cpp)
    target_link_libraries(ludus_sdk_render_graph_merging PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
    target_compile_options(ludus_sdk_render_graph_merging PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_render_graph_merging SHADERS renderer_composite)
    foreach(merge_fixture IN ITEMS merge merge_split)
        set(merge_staged "${CMAKE_CURRENT_BINARY_DIR}/rg4-inputs/${merge_fixture}")
        file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/${merge_fixture}/" DESTINATION "${merge_staged}"
            PATTERN "*.in" EXCLUDE)
        file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/offscreen/main_shaders" DESTINATION "${merge_staged}")
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../rg2/${merge_fixture}/main.lushader.json.in"
            "${merge_staged}/main.lushader.json" @ONLY)
        set(merge_name rg4_${merge_fixture})
        ludus_compile_render_graph(TARGET ludus_sdk_render_graph_merging NAME ${merge_name}
            MANIFEST "${merge_staged}/main.lushader.json" RUNTIME_PACKAGE)
        string(TOUPPER "${merge_name}" merge_constant)
        add_custom_command(OUTPUT "${rg3_embedded}/${merge_name}_package.h"
            COMMAND "${CMAKE_COMMAND}" "-DINPUT=${${merge_name}_RUNTIME_PACKAGE}"
                "-DOUTPUT=${rg3_embedded}/${merge_name}_package.h" -DNAME=${merge_constant}_PACKAGE
                -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
            DEPENDS "${${merge_name}_RUNTIME_PACKAGE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake" VERBATIM)
        target_sources(ludus_sdk_render_graph_merging PRIVATE "${rg3_embedded}/${merge_name}_package.h")
    endforeach()
    target_include_directories(ludus_sdk_render_graph_merging PRIVATE "${rg3_embedded}")
    set_target_properties(ludus_sdk_render_graph_merging PROPERTIES INSTALL_RPATH "@executable_path/../lib")
    ludus_install_denoiser_runtime(TARGET ludus_sdk_render_graph_merging DESTINATION lib COMPONENT RenderGraphMerging)
    install(TARGETS ludus_sdk_render_graph_merging RUNTIME DESTINATION bin COMPONENT RenderGraphMerging)
endif()

# Managed bilinear pipelines: the consumer rewrites the cooked offscreen graph into a half-extent scene
# pass and a BilinearUpscale pass, draws it without a program cache and then twice with one shared
# cache, and requires one shared native upscale pipeline and byte-identical exports
# (render_graph_bilinear.cpp).
add_executable(ludus_sdk_render_graph_bilinear_consumer ../render_graph_bilinear.cpp)
target_link_libraries(ludus_sdk_render_graph_bilinear_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_render_graph_bilinear_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_render_graph_bilinear_consumer SHADERS renderer_composite)
ludus_compile_render_graph(TARGET ludus_sdk_render_graph_bilinear_consumer NAME rg3_bilinear
    MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/offscreen/main.lushader.json")
if(EMSCRIPTEN)
    # As above: report a stack overflow instead of corrupting the allocator's static state.
    target_link_options(ludus_sdk_render_graph_bilinear_consumer PRIVATE -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
        -sSTACK_OVERFLOW_CHECK=2)
    set_target_properties(ludus_sdk_render_graph_bilinear_consumer PROPERTIES OUTPUT_NAME render-graph-bilinear SUFFIX ".js")
    configure_file(../render-graph-bilinear.html render-graph-bilinear.html COPYONLY)
endif()

if(NOT EMSCRIPTEN)
    add_subdirectory(../world_features world-features)
endif()

# Cook the same RT2 template from the SDK's installed sources and run it across World snapshot edits.
if(NOT EMSCRIPTEN AND NOT WIN32)
    set(diffuse_source "${Ludus_DIR}/render_graph/templates/hybrid_indirect_diffuse")
    set(diffuse_staged "${CMAKE_CURRENT_BINARY_DIR}/hybrid_indirect_diffuse_source")
    foreach(file main.lurender.json library.lurender.json main_shaders/geometry.lusl main_shaders/color.lusl
            main_shaders/depth.lusl main_shaders/shade.lusl main_shaders/closest.lusl main_shaders/miss.lusl)
        configure_file("${diffuse_source}/${file}" "${diffuse_staged}/${file}" COPYONLY)
    endforeach()
    if(APPLE)
        set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\"]")
    else()
        set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\"]")
    endif()
    configure_file("${diffuse_source}/main.lushader.json.in"
        "${diffuse_staged}/main.lushader.json" @ONLY)
    add_executable(ludus_sdk_hybrid_indirect_diffuse_consumer ../hybrid_diffuse.cpp)
    target_link_libraries(ludus_sdk_hybrid_indirect_diffuse_consumer
        PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime Ludus::FoundationThreading)
    target_compile_options(ludus_sdk_hybrid_indirect_diffuse_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_hybrid_indirect_diffuse_consumer SHADERS renderer_composite)
    ludus_compile_render_graph(TARGET ludus_sdk_hybrid_indirect_diffuse_consumer NAME hybrid_indirect_diffuse
        MANIFEST "${diffuse_staged}/main.lushader.json" RUNTIME_PACKAGE)
    set(diffuse_embedded "${rg3_embedded}/hybrid_indirect_diffuse_package.h")
    add_custom_command(OUTPUT "${diffuse_embedded}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${hybrid_indirect_diffuse_RUNTIME_PACKAGE}"
            "-DOUTPUT=${diffuse_embedded}" -DNAME=HYBRID_INDIRECT_DIFFUSE_PACKAGE
            -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
        DEPENDS "${hybrid_indirect_diffuse_RUNTIME_PACKAGE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_bytes.cmake"
        VERBATIM)
    target_sources(ludus_sdk_hybrid_indirect_diffuse_consumer PRIVATE "${diffuse_embedded}")
    target_include_directories(ludus_sdk_hybrid_indirect_diffuse_consumer PRIVATE "${rg3_embedded}")
    enable_testing()
    add_subdirectory(../patch_seam patch-seam)
    add_test(NAME ludus_sdk_hybrid_indirect_diffuse_consumer COMMAND ludus_sdk_hybrid_indirect_diffuse_consumer)
    set_tests_properties(ludus_sdk_hybrid_indirect_diffuse_consumer PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 210)
endif()

if(NOT EMSCRIPTEN AND NOT WIN32)
    add_subdirectory(../world_records world-records)
    add_subdirectory(../external_inputs external-inputs)
    # The shipped knife-edge and single-slit Worlds through the installed Virtual detector graph (issue 4165).
    add_subdirectory(../diffraction_worlds diffraction-worlds)
    add_subdirectory(../wave_camera_aperture wave-camera-aperture)
    add_executable(ludus_sdk_ray_storage_consumer ../ray_storage.cpp)
    target_link_libraries(ludus_sdk_ray_storage_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem
        Ludus::FoundationTime Ludus::FoundationThreading Ludus::FoundationLogging)
    target_compile_options(ludus_sdk_ray_storage_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_ray_storage_consumer SHADERS renderer_composite)
    # The layout and sensitivity checks run the SDK's Python verifier.
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(storage_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/ray_storage_bindings")
    function(compile_ray_storage name storage_language storage_function)
        set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/${name}")
        foreach(stage geometry color depth)
            configure_file("${scene_ray_source}/main_shaders/${stage}.slang" "${staged}/main_shaders/${stage}.slang" COPYONLY)
        endforeach()
        foreach(file surface.slang storage.${storage_language})
            configure_file("${storage_source}/${file}" "${staged}/main_shaders/${file}" COPYONLY)
        endforeach()
        configure_file("${storage_source}/main.lurender.json" "${staged}/main.lurender.json" COPYONLY)
        configure_file("${storage_source}/main.lushader.json.in" "${staged}/main.lushader.json" @ONLY)
        ludus_compile_render_graph(TARGET ludus_sdk_ray_storage_consumer NAME ${name}
            MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
        set(${name}_RUNTIME_PACKAGE "${${name}_RUNTIME_PACKAGE}" PARENT_SCOPE)
    endfunction()

    string(JSON storage_profile GET "${RG2_TEST_PROFILES}" 0)
    set(verifier "${CMAKE_CURRENT_SOURCE_DIR}/../verify_ray_storage.py")
    foreach(storage_language lusl slang)
        set(name ray_storage_${storage_language})
        compile_ray_storage(${name} ${storage_language} GenerateRay)
        compile_ray_storage(${name}_mixed ${storage_language} GenerateMixedRay)
        cmake_path(GET ${name}_RUNTIME_PACKAGE PARENT_PATH package_directory)
        cmake_path(GET ${name}_mixed_RUNTIME_PACKAGE PARENT_PATH mixed_directory)
        add_test(NAME ludus_sdk_${name}_layout COMMAND "${Python3_EXECUTABLE}" -O "${verifier}"
            layout "${package_directory}/package" "${storage_profile}" "${mixed_directory}/package")
        if(APPLE AND storage_language STREQUAL "lusl")
            add_test(NAME ludus_sdk_ray_storage_sensitivity COMMAND "${CMAKE_COMMAND}" -E env
                "PYTHONPATH=${Ludus_DIR}/render_graph" "${Python3_EXECUTABLE}" -O "${verifier}" sensitivity
                "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/${name}/main.lushader.json"
                "${Ludus_DIR}/shaders" "${LUDUS_SLANG_COMPILER}"
                "${LUDUS_SPIRV_CROSS}" "$<TARGET_FILE:ludus_sdk_ray_storage_consumer>")
            # Without native ray queries (the hosted runners' Apple Paravirtual device) the
            # consumer reports 77, and the check skips with it.
            set_tests_properties(ludus_sdk_ray_storage_sensitivity PROPERTIES TIMEOUT 240 SKIP_RETURN_CODE 77)
        endif()
        add_test(NAME ludus_sdk_${name} COMMAND ludus_sdk_ray_storage_consumer
            "${package_directory}" "${name}.lurgrt" "${mixed_directory}" "${name}_mixed.lurgrt")
        # An adapter without native ray queries, including Apple's Paravirtual device, skips with 77.
        set_tests_properties(ludus_sdk_${name} PROPERTIES TIMEOUT 210 SKIP_RETURN_CODE 77)
    endforeach()
endif()

if(NOT EMSCRIPTEN AND NOT WIN32)
    # A graph of its own that reads the planar mask and detector frame queries (issue 4166), run on the GPU.
    add_executable(ludus_sdk_planar_mask_consumer ../planar_mask.cpp)
    target_link_libraries(ludus_sdk_planar_mask_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem
        Ludus::FoundationTime Ludus::FoundationThreading Ludus::FoundationLogging)
    target_compile_options(ludus_sdk_planar_mask_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_planar_mask_consumer SHADERS renderer_composite)
    set(planar_mask_source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/planar_mask")
    set(planar_mask_staged "${CMAKE_CURRENT_BINARY_DIR}/rg3-inputs/planar_mask")
    file(COPY "${planar_mask_source}/" DESTINATION "${planar_mask_staged}" PATTERN "*.in" EXCLUDE)
    configure_file("${planar_mask_source}/main.lushader.json.in" "${planar_mask_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_sdk_planar_mask_consumer NAME rg2_planar_mask
        MANIFEST "${planar_mask_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_planar_mask_RUNTIME_PACKAGE PARENT_PATH planar_mask_directory)
    add_test(NAME ludus_sdk_planar_mask COMMAND ludus_sdk_planar_mask_consumer
        "${planar_mask_directory}" rg2_planar_mask.lurgrt)
    set_tests_properties(ludus_sdk_planar_mask PROPERTIES TIMEOUT 210 SKIP_RETURN_CODE 77)
endif()

if(NOT EMSCRIPTEN)
    add_subdirectory(../environment environment)
endif()

if(NOT EMSCRIPTEN)
    add_subdirectory(../ray_traversal ray-traversal)
endif()

if(APPLE AND NOT EMSCRIPTEN)
    enable_language(OBJCXX)
    include(../dedicated_ray/graph.cmake)
    ludus_add_dedicated_ray_consumer(ludus_sdk_dedicated_ray_acceptance)
endif()
