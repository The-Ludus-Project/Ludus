# Private raw-accumulation access; no public SDK API and omitted when tests are off.
if(LUDUS_BUILD_TESTS)
    set_source_files_properties(src/renderer.cpp src/render_graph.cpp src/render_graph_deferred.cpp
        src/render_graph_atmosphere.cpp PROPERTIES COMPILE_DEFINITIONS LUDUS_RENDERER_TEST_READBACK=1)
endif()
# The LTC table (docs/development/ltc-table.md) is fitted offline by tools/ltc-fit into data/ltc_table.bin with its
# layout in shaders/ltc_table_layout.h. The build embeds the binary as C++ for the CPU lookup and the GPU upload.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(ludus_ltc_table_source "${CMAKE_CURRENT_BINARY_DIR}/generated/ltc_table_data.cpp")
add_custom_command(
    OUTPUT "${ludus_ltc_table_source}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_ltc_table.py"
            --table "${CMAKE_CURRENT_SOURCE_DIR}/data/ltc_table.bin"
            --layout "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table_layout.h"
            --output "${ludus_ltc_table_source}"
    DEPENDS "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_ltc_table.py" "${CMAKE_CURRENT_SOURCE_DIR}/data/ltc_table.bin"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table_layout.h"
    COMMENT "Embedding the LTC table"
    VERBATIM)
# The generated table is about 213,000 lines of constant data with no arithmetic, so the renderer and both
# renderer test executables link one compiled copy instead of compiling it with each target's flags.
add_library(ludus_renderer_ltc_table_data OBJECT "${ludus_ltc_table_source}")
target_include_directories(ludus_renderer_ltc_table_data PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(ludus_renderer_ltc_table_data PRIVATE Ludus::FoundationContainers)
ludus_apply_project_defaults(ludus_renderer_ltc_table_data)
# RT1's multiple-scattering GGX profile reads a directional-albedo table generated offline by
# tools/ggx-albedo/generate_ggx_albedo_table.py into data/ggx_albedo_table.bin, with its layout in
# shaders/ggx_albedo_table_layout.h (docs/architecture/renderer-systems.md#multiple-scattering-ggx-profile).
set(ludus_ggx_albedo_table_source "${CMAKE_CURRENT_BINARY_DIR}/generated/ggx_albedo_table_data.cpp")
add_custom_command(
    OUTPUT "${ludus_ggx_albedo_table_source}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_ggx_albedo_table.py"
            --table "${CMAKE_CURRENT_SOURCE_DIR}/data/ggx_albedo_table.bin"
            --layout "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ggx_albedo_table_layout.h"
            --output "${ludus_ggx_albedo_table_source}"
    DEPENDS "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_ggx_albedo_table.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/data/ggx_albedo_table.bin"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ggx_albedo_table_layout.h"
    COMMENT "Embedding the GGX albedo table"
    VERBATIM)
set_source_files_properties("${ludus_ggx_albedo_table_source}" PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_SOURCE_DIR}/src")

# The baker and deterministic-backend tests share the same probe implementation.
# Probe-grid validation needs no tracer. Its own position-independent object lets a native game module
# that decodes cooked lighting (the built-in World provider) link it without the rest of the renderer.
add_library(ludus_renderer_probe_grid OBJECT src/probe_grid.cpp)
target_include_directories(ludus_renderer_probe_grid PRIVATE include)
target_link_libraries(ludus_renderer_probe_grid PRIVATE
    Ludus::FoundationContainers Ludus::FoundationGeometry Ludus::FoundationMath Ludus::FoundationThreading
    Ludus::GraphicsRhi Ludus::RenderGraphFormat Ludus::SceneFormat)
set_target_properties(ludus_renderer_probe_grid PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(ludus_renderer_probe_grid PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
ludus_apply_project_defaults(ludus_renderer_probe_grid)

add_library(ludus_renderer_probe_volume OBJECT src/probe_volume.cpp)
target_include_directories(ludus_renderer_probe_volume PRIVATE include)
target_link_libraries(ludus_renderer_probe_volume PRIVATE
    Ludus::FoundationContainers Ludus::FoundationGeometry Ludus::FoundationMath Ludus::FoundationThreading
    Ludus::GraphicsRhi Ludus::RenderGraphFormat Ludus::SceneFormat)
target_compile_options(ludus_renderer_probe_volume PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
ludus_apply_project_defaults(ludus_renderer_probe_volume)

add_library(ludus_graphics_renderer STATIC src/light_transformer_graph.cpp src/light_transformer_encoded_queries.cpp src/light_transformer_encoder.cpp src/light_transformer_topology.cpp src/light_transformer.cpp src/point_neighbors.cpp src/render_script_work.cpp src/surface_points.cpp src/gpu_denoiser.cpp src/denoising.cpp src/render_graph.cpp src/render_graph_forward.cpp src/render_graph_deferred.cpp src/raster_mesh_lights.cpp src/raster_mesh_light_polygons.cpp src/raster_mesh_light_grid.cpp src/raster_mesh_light_shadows.cpp src/directional_near_cascade.cpp src/render_graph_scene_resources.cpp src/scene_material.cpp src/texture_mip_chain.cpp src/visibility_buffer.cpp src/render_graph_ray.cpp src/render_graph_ray_path.cpp src/render_graph_capture.cpp src/render_graph_capture_tiles.cpp src/result_readback.cpp src/render_graph_failures.cpp src/render_graph_upscale.cpp src/render_graph_ordered.cpp src/render_graph_program_cache.cpp src/render_graph_metalfx.cpp src/render_graph_ray_scene.cpp src/gpu_preview_ray.cpp src/gpu_preview_camera.cpp src/gpu_preview_graph.cpp src/render_graph_storage.cpp src/scene_shader.cpp src/render_graph_activation.cpp src/render_graph_pool.cpp src/renderer.cpp src/world_grid.cpp src/uniform_set_table.cpp src/viewport.cpp src/views.cpp src/overlays.cpp src/selection_outline.cpp src/lighting.cpp src/hair_card.cpp src/skin_diffusion.cpp src/static_lighting.cpp src/static_lighting_corners.cpp "$<TARGET_OBJECTS:ludus_renderer_probe_grid>" "$<TARGET_OBJECTS:ludus_renderer_probe_volume>" src/environment.cpp src/atmosphere_environment.cpp src/sdr_compositor.cpp src/reference_bsdf.cpp src/reference_fiber.cpp src/reference_strand_intersection.cpp src/reference_strand_scene.cpp src/reference_strand_capture.cpp src/reference_coating.cpp src/reference_dielectric.cpp src/reference_medium.cpp src/reference_subsurface.cpp src/ltc_table.cpp "$<TARGET_OBJECTS:ludus_renderer_ltc_table_data>" src/ggx_albedo_table.cpp "${ludus_ggx_albedo_table_source}" src/reference_scene.cpp src/reference_path.cpp src/reference_path_trace.cpp src/reference_light_sampling.cpp src/reference_compute.cpp src/metropolis.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/external_input.cpp src/render_graph_browser_selection.cpp src/dynamic_diffuse.cpp src/render_graph_screen_space_gi.cpp src/render_graph_atmosphere.cpp src/voxel_cloud.cpp src/render_graph_clear_glass.cpp src/render_graph_antialiasing.cpp src/render_graph_world_features.cpp src/world_feature.cpp src/analytic_surface.cpp src/voxel_query.cpp src/voxel_bounds.cpp src/bounded_field.cpp src/scene_participation.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/rain.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/world_optics.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/planar_screen.cpp)
target_link_libraries(ludus_graphics_renderer PRIVATE Ludus::FoundationParsingJson)
target_sources(ludus_graphics_renderer PRIVATE src/graph_execution.cpp src/graph_capture_placement.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/cpu_ray.cpp src/cpu_graph.cpp src/graph_executors.cpp src/graph_schedule.cpp src/graph_placement.cpp src/graph_residency.cpp src/graph_transfer.cpp src/graph_frame.cpp src/graph_frame_worker.cpp src/cpu_geometry.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/foliage.cpp src/foliage_visibility.cpp src/foliage_wind.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/dynamic_ray_scene.cpp src/skinning.cpp src/skin_pose_table.cpp src/compute_skinning.cpp src/motion_pass.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/terrain_normals.cpp src/terrain_levels.cpp src/static_cluster_view.cpp
    src/mesh_upload.cpp src/mesh_changes.cpp)
# The renderer binds the LUSL recipes its callers compile by the recipes' generated slot tables
# (LUSL L5d wave 2). Lowering needs only luslc, so builds without offline shader tools keep them.
ludus_generate_renderer_shader_slots(TARGET ludus_graphics_renderer SHADERS
    renderer_composite renderer_overlay renderer_grid renderer_selection_mask renderer_selection_outline
    renderer_point_neighbors renderer_light_transformer_encoder renderer_light_transformer_decoder
    renderer_light_transformer_encoded_queries renderer_script_writes renderer_script_sum renderer_compute_skinning
    wave_camera_aperture_psf wave_camera_aperture_convolve wave_camera_aperture_ensemble)
# Minimal SDK builds can omit offline shader tools and reject explicit atmosphere requests.
if(LUDUS_SLANG_COMPILER)
    # The deferred GI trial runs on Metal and Vulkan. The Windows shader path
    # cannot compile its inline ray-query compute recipe.
    if(NOT EMSCRIPTEN AND NOT WIN32)
        ludus_compile_renderer_shaders(TARGET ludus_graphics_renderer SHADERS
            renderer_screen_space_gi_resolve renderer_screen_space_gi_trace renderer_screen_space_gi_composite
            renderer_dynamic_diffuse renderer_dynamic_diffuse_composite)
        target_compile_definitions(ludus_graphics_renderer PRIVATE LUDUS_RENDERER_SCREEN_SPACE_GI=1)
    endif()
    # The compiled LUSL skin diffusion and atmosphere recipes bring their slot tables.
    ludus_compile_renderer_shaders(TARGET ludus_graphics_renderer SHADERS
        renderer_atmosphere_transmittance renderer_atmosphere_multiple renderer_atmosphere_sky
        renderer_atmosphere_display renderer_atmosphere_cloud_shadow renderer_atmosphere_voxel_cloud_copy
        renderer_atmosphere_deferred renderer_atmosphere_sky_directions renderer_atmosphere_sky_visibility
        renderer_atmosphere_environment renderer_atmosphere_environment_probe renderer_skin_deferred renderer_atmosphere_skin_deferred renderer_skin_blur
        renderer_skin_composite renderer_sdr_composite renderer_clear_glass renderer_clear_glass_background
        renderer_antialiasing renderer_deferred_lighting_view renderer_atmosphere_deferred_view)
    target_compile_definitions(ludus_graphics_renderer PRIVATE LUDUS_RENDERER_ATMOSPHERE_SHADERS=1
        LUDUS_RENDERER_LIGHTING_VIEW_SHADERS=1
        LUDUS_RENDERER_SKIN_SHADERS=1 LUDUS_RENDERER_SDR_COMPOSITE=1 LUDUS_RENDERER_CLEAR_GLASS_SHADERS=1
        LUDUS_RENDERER_ANTIALIASING_SHADERS=1)
else()
    # The skin and atmosphere bindings still use the slot tables; the passes report Unsupported without the shaders.
    ludus_generate_renderer_shader_slots(TARGET ludus_graphics_renderer SHADERS
        renderer_skin_blur renderer_skin_composite renderer_atmosphere_display)
endif()
target_sources(ludus_graphics_renderer PRIVATE src/wave_tracing.cpp src/wave_camera_aperture.cpp src/wave_scene_queries.cpp src/wave_connection.cpp
    src/wave_edge_diffraction.cpp src/wave_sampling.cpp src/wave_polarization.cpp
    src/wave_fraunhofer_diffraction.cpp src/spectral_sensor.cpp src/scene_edge_hit.cpp
    src/scene_edge_visibility.cpp src/virtual_detector.cpp src/optical_slice.cpp src/measurement.cpp)
target_sources(ludus_graphics_renderer PRIVATE src/reference_sky.cpp)
add_library(Ludus::GraphicsRenderer ALIAS ludus_graphics_renderer)
install(FILES "${PROJECT_SOURCE_DIR}/third_party/pbrt/LICENSE.txt" DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/licenses" RENAME pbrt-LICENSE)
include(EngineDenoiserOptions)
if(LUDUS_ENABLE_OIDN)
    target_compile_definitions(ludus_graphics_renderer PRIVATE LUDUS_ENABLE_OIDN=1)
    target_link_libraries(ludus_graphics_renderer PRIVATE OpenImageDenoise)
    # The SDK carries the OIDN runtime beside its own CMake package so consumers and
    # packaged games link and load the same verified release; see LudusConfig.cmake.in.
    cmake_path(GET OpenImageDenoise_DIR PARENT_PATH ludus_oidn_cmake_directory)
    cmake_path(GET ludus_oidn_cmake_directory PARENT_PATH ludus_oidn_library_directory)
    cmake_path(GET ludus_oidn_library_directory PARENT_PATH ludus_oidn_prefix)
    set(LUDUS_OIDN_RUNTIME_LIBRARIES "${LUDUS_OIDN_RUNTIME_LIBRARIES}" PARENT_SCOPE)
    # Install-name link chains are preserved; the package's IMPORTED_LOCATION is the versioned file.
    install(DIRECTORY "${ludus_oidn_library_directory}/" DESTINATION lib USE_SOURCE_PERMISSIONS
        FILES_MATCHING PATTERN "libOpenImageDenoise*.dylib" PATTERN "libtbb*.dylib" PATTERN "cmake" EXCLUDE)
    install(DIRECTORY "${OpenImageDenoise_DIR}/" DESTINATION lib/cmake/OpenImageDenoise-2.5.1)
    list(TRANSFORM LUDUS_OIDN_LICENSE_FILES PREPEND "${ludus_oidn_prefix}/doc/" OUTPUT_VARIABLE ludus_oidn_licenses)
    install(FILES ${ludus_oidn_licenses} DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/licenses/OpenImageDenoise")
    ludus_sdk_register_dependency(OpenImageDenoise "2.5.1" "Apache-2.0" bundled)
endif()
set_target_properties(ludus_graphics_renderer PROPERTIES EXPORT_NAME GraphicsRenderer)
target_sources(ludus_graphics_renderer PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/graphics/renderer/cpu_ray.hpp
    include/ludus/graphics/renderer/cpu_graph.hpp
    include/ludus/graphics/renderer/graph_executors.hpp
    include/ludus/graphics/renderer/graph_schedule.hpp
    include/ludus/graphics/renderer/graph_placement.hpp
    include/ludus/graphics/renderer/graph_execution.hpp
    include/ludus/graphics/renderer/graph_capture_placement.hpp
    include/ludus/graphics/renderer/graph_transfer.hpp
    include/ludus/graphics/renderer/graph_frame.hpp
    include/ludus/graphics/renderer/static_cluster_view.hpp
    include/ludus/graphics/renderer/foliage.hpp
    include/ludus/graphics/renderer/foliage_wind.hpp
    include/ludus/graphics/renderer/dynamic_ray_scene.hpp
    include/ludus/graphics/renderer/skinning.hpp
    include/ludus/graphics/renderer/light_transformer_encoder.hpp
    include/ludus/graphics/renderer/light_transformer.hpp
    include/ludus/graphics/renderer/point_neighbors.hpp
    include/ludus/graphics/renderer/render_script_work.hpp
    include/ludus/graphics/renderer/surface_points.hpp
    include/ludus/graphics/renderer/scene_shader_layout.h
    include/ludus/graphics/renderer/scene_query_layout.h
    include/ludus/graphics/renderer/analytic_surface.hpp
    include/ludus/graphics/renderer/planar_screen.hpp
    include/ludus/graphics/renderer/world_optics.hpp
    include/ludus/graphics/renderer/bounded_field.hpp
    include/ludus/graphics/renderer/virtual_detector_layout.h
    include/ludus/graphics/renderer/virtual_detector.hpp
    include/ludus/graphics/renderer/optical_slice.hpp
    include/ludus/graphics/renderer/measurement.hpp
    include/ludus/graphics/renderer/voxel_query.hpp
    include/ludus/graphics/renderer/scene_shader.hpp
    include/ludus/graphics/renderer/external_input.hpp
    include/ludus/graphics/renderer/camera_candidates.hpp
    include/ludus/graphics/renderer/scene_participation.hpp
    include/ludus/graphics/renderer/wave_tracing.hpp
    include/ludus/graphics/renderer/wave_camera_aperture.hpp
    include/ludus/graphics/renderer/wave_camera_aperture_layout.h
    include/ludus/graphics/renderer/render_graph.hpp
    include/ludus/graphics/renderer/render_graph_activation.hpp
    include/ludus/graphics/renderer/render_graph_capture.hpp
    include/ludus/graphics/renderer/result_readback.hpp
    include/ludus/graphics/renderer/denoising.hpp
    include/ludus/graphics/renderer/world_feature.hpp
    include/ludus/graphics/renderer/renderer.hpp
    include/ludus/graphics/renderer/atmosphere.hpp
    include/ludus/graphics/renderer/voxel_cloud.hpp
    include/ludus/graphics/renderer/world_grid.hpp
    include/ludus/graphics/renderer/rain.hpp
    include/ludus/graphics/renderer/views.hpp
    include/ludus/graphics/renderer/overlays.hpp
    include/ludus/graphics/renderer/selection_outline.hpp
    include/ludus/graphics/renderer/materials.hpp
    include/ludus/graphics/renderer/texture_mip_chain.hpp
    include/ludus/graphics/renderer/environment.hpp
    include/ludus/graphics/renderer/static_lighting.hpp
    include/ludus/graphics/renderer/deferred_layout.h
    include/ludus/graphics/renderer/lighting_layout.h
    include/ludus/graphics/renderer/light_selection.hpp
    include/ludus/graphics/renderer/lighting.hpp
    include/ludus/graphics/renderer/hair_card.hpp
    include/ludus/graphics/renderer/tone_mapping.hpp
    include/ludus/graphics/renderer/reference.hpp
    include/ludus/graphics/renderer/reference_path_trace.hpp
    include/ludus/graphics/renderer/reference_strand.hpp
    include/ludus/graphics/renderer/gpu_preview.hpp
    include/ludus/graphics/renderer/viewport_frame.hpp
    include/ludus/graphics/renderer/viewport.hpp)
target_link_libraries(ludus_graphics_renderer PUBLIC Ludus::FoliagePages Ludus::FoundationMemory)
# cpu_ray.hpp gives CPU-compiled scene kernels the renderer's packed World.
target_link_libraries(ludus_graphics_renderer PUBLIC Ludus::RenderGraphCpu)
target_link_libraries(ludus_graphics_renderer PUBLIC Ludus::WorldCells Ludus::ContentVoxel Ludus::FoundationGeometry Ludus::FoundationBase Ludus::FoundationMath Ludus::FoundationThreading Ludus::GraphicsRhi Ludus::RenderGraphFormat Ludus::SceneFormat
    # render_graph_activation.hpp matches offline Metal libraries by SHA-256.
    PUBLIC Ludus::FoundationHash
    # external_input.hpp shares ownership of immutable publications.
    PUBLIC Ludus::FoundationMemory
    PRIVATE Ludus::GraphicsTerrain Ludus::FoundationContainers Ludus::FoundationProfiling Ludus::FoundationThreadingProfiling Ludus::FoundationTime Ludus::Resources)
# CPU reference paths and their test oracles use the same non-contracted arithmetic.
target_sources(ludus_graphics_renderer PRIVATE src/reference_pane_shadow.cpp)
target_compile_options(ludus_graphics_renderer PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
ludus_apply_project_defaults(ludus_graphics_renderer)
if(EMSCRIPTEN)
    # Activation runs beneath the host's frame on the browser's default 64 KiB stack; catch
    # tens-of-KiB RenderGraphPrograms temporaries during compilation, as Resources does.
    set_source_files_properties(src/render_graph_activation.cpp PROPERTIES COMPILE_OPTIONS -Wframe-larger-than=16384)
endif()
# Evaluated screens as World Data elements, for hosts that extract diffraction boundaries (#4217). No RHI work.
add_library(ludus_world_boundaries STATIC src/world_boundaries.cpp src/world_contours.cpp)
add_library(Ludus::WorldBoundaries ALIAS ludus_world_boundaries)
set_target_properties(ludus_world_boundaries PROPERTIES EXPORT_NAME WorldBoundaries)
target_sources(ludus_world_boundaries PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/graphics/renderer/world_boundaries.hpp)
target_link_libraries(ludus_world_boundaries PUBLIC Ludus::FoundationGeometry Ludus::GraphicsRenderer Ludus::WorldData)
ludus_apply_project_defaults(ludus_world_boundaries)
install(TARGETS ludus_world_boundaries EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
# Keep the World session, extraction and publication dependencies local to hosts that prepare collections.
add_library(ludus_world_preparation STATIC src/world_preparation.cpp)
add_library(Ludus::WorldPreparation ALIAS ludus_world_preparation)
set_target_properties(ludus_world_preparation PROPERTIES EXPORT_NAME WorldPreparation)
target_sources(ludus_world_preparation PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/graphics/renderer/world_preparation.hpp)
target_link_libraries(ludus_world_preparation PUBLIC Ludus::GraphicsRenderer Ludus::WorldDataPublication)
ludus_apply_project_defaults(ludus_world_preparation)
install(TARGETS ludus_world_preparation EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(TARGETS ludus_graphics_renderer EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
# Source is cooked by the existing installed shader helper; no runtime compiler dependency.
install(FILES include/ludus/graphics/renderer/detail/deferred_binding_slots.inc
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ludus/graphics/renderer/detail")
install(FILES "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format/conductor_spectrum.h" "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format/material.h" "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format/material_program.h" "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/scene_data.h" include/ludus/graphics/renderer/scene_shader_layout.h include/ludus/graphics/renderer/scene_query_layout.h include/ludus/graphics/renderer/virtual_detector_layout.h include/ludus/graphics/renderer/lighting_layout.h include/ludus/graphics/renderer/deferred_layout.h include/ludus/graphics/renderer/detail/deferred_binding_slots.inc shaders/renderer_deferred_fullscreen.slang shaders/renderer_atmosphere.lusl shaders/renderer_atmosphere_layout.luslh include/ludus/graphics/renderer/lighting_layout.luslh shaders/renderer_atmosphere_layout.h shaders/renderer_atmosphere_transport.slang shaders/renderer_atmosphere_celestial.slang shaders/renderer_atmosphere_surface.slang shaders/renderer_cloud_layer.slang shaders/renderer_aurora_layer.slang shaders/renderer_voxel_cloud.slang shaders/renderer_mesh_lights.slang shaders/renderer_deferred_depth.lusl shaders/recipes.json shaders/renderer_light_transformer_query.slang "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/detail/light_transformer_encoder_layout.h" "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/detail/light_transformer_layout.h" "${PROJECT_SOURCE_DIR}/modules/foundation/geometry/shaders/point_search.slang" "${PROJECT_SOURCE_DIR}/modules/foundation/geometry/include/ludus/foundation/geometry/detail/point_search_layout.h" shaders/renderer_gpu_preview_layout.h shaders/scene_shader.slang shaders/stochastic_reuse.slang shaders/primary_hit_record.slang shaders/scene_query.slang shaders/scene_analytic.slang shaders/scene_field.slang shaders/emitter_chord.slang shaders/scene_edge_hit.slang shaders/scene_edge_visibility.slang shaders/scene_detector.slang shaders/geometry_sampling_layout.h shaders/photon_layout.h shaders/scene_payload.slang shaders/visibility_buffer.slang shaders/ray_shader.slang shaders/ray_shader.luslh shaders/scene_shader.luslh shaders/scene_payload.luslh shaders/scene_triangle_queries.luslh shaders/ray_triangle_loop.slang shaders/ray_line_visibility.slang shaders/ray_bvh_nodes.slang shaders/ray_bvh_box.slang shaders/ray_bvh_traversal.slang shaders/renderer_flat.lusl shaders/renderer_composite.lusl shaders/renderer_sdr_composite.lusl shaders/renderer_overlay.lusl shaders/renderer_selection_mask.lusl shaders/renderer_selection_outline.lusl shaders/renderer_grid.lusl shaders/renderer_material.lusl shaders/probe_volume_layout.h shaders/renderer_shadow.lusl shaders/renderer_output.lusl shaders/display_tone_mapping.slang shaders/renderer_gpu_preview.slang shaders/renderer_gpu_preview_software.slang shaders/renderer_gpu_preview_visibility_full.slang shaders/renderer_gpu_preview_hit_cached.slang shaders/renderer_gpu_preview_group32.slang shaders/renderer_gpu_preview_group64.slang shaders/renderer_gpu_preview_group128.slang shaders/renderer_gpu_preview_group8x8.slang shaders/renderer_gpu_preview_image.lusl shaders/renderer_reference.lusl shaders/renderer_reference_strand.lusl shaders/renderer_reference_strand_bridge.slang shaders/renderer_reference_strand_bridge.luslh shaders/reference_fiber.slang shaders/reference_fiber_layout.h shaders/reference_strand_scene.slang shaders/reference_strand_intersection.slang shaders/reference_strand_layout.h shaders/reference_strand_layout.luslh shaders/renderer_reference_optical.lusl shaders/renderer_reference_repeat_closest.lusl shaders/renderer_reference_repeat_visibility.lusl shaders/renderer_reference_permuted.lusl shaders/renderer_reference_transport.luslh shaders/renderer_reference_bindings.slang shaders/renderer_reference_bindings.luslh shaders/renderer_reference_optical_bindings.slang shaders/renderer_reference_optical_bindings.luslh shaders/renderer_reference_sky_layout.luslh shaders/ggx_albedo_table_layout.luslh shaders/wave_connection_layout.luslh shaders/wave_sampling_layout.luslh shaders/renderer_reference_layout.h shaders/metropolis_layout.h shaders/reference_light_sampling.slang shaders/renderer_surface_functions.slang shaders/renderer_eye.slang shaders/material_scattering.slang shaders/material_program.slang shaders/coated_diffuse.slang shaders/dielectric.slang shaders/reference_medium.slang shaders/reference_subsurface.slang shaders/coated_diffuse_layout.h shaders/renderer_environment_layout.h shaders/renderer_lit.lusl shaders/renderer_clear_coat_trial.lusl shaders/renderer_lit.luslh shaders/renderer_deferred_material.lusl shaders/renderer_deferred_lighting.lusl shaders/renderer_deferred_lighting_bindings.slang shaders/renderer_lit_bindings.slang shaders/renderer_environment_layout.luslh shaders/probe_volume_layout.luslh shaders/ltc_table.slang shaders/ltc_table_layout.h shaders/ggx_albedo_table.slang shaders/ggx_albedo_table_layout.h DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")
install(FILES
    shaders/triangle_loop_queries.luslh
    shaders/compute_bvh_queries.luslh
    shaders/query_providers.json
    shaders/renderer_lusl_layout_probe.lusl
    shaders/renderer_gpu_preview_layout.luslh
    shaders/renderer_reference_layout.luslh
    include/ludus/graphics/renderer/scene_shader_layout.luslh
    include/ludus/graphics/renderer/virtual_detector_layout.luslh
    include/ludus/graphics/renderer/deferred_layout.luslh
    include/ludus/graphics/renderer/wave_camera_aperture_layout.luslh
    shaders/wave_camera_aperture_psf.lusl
    shaders/wave_camera_aperture_convolve.lusl
    shaders/wave_camera_aperture_ensemble.lusl
    include/ludus/graphics/renderer/detail/deferred_binding_slots.luslh
    shaders/renderer_deferred_fullscreen.luslh
    shaders/skin_diffusion_layout.luslh
    shaders/renderer_skin_diffusion.luslh
    shaders/skinning_layout.h
    shaders/foliage_wind_layout.h
    shaders/foliage_wind_layout.luslh
    shaders/foliage_wind.luslh
    shaders/renderer_foliage_wind_bindings.slang
    shaders/renderer_lit_foliage_wind.lusl
    shaders/renderer_material_foliage_wind.lusl
    shaders/skinning_layout.luslh
    shaders/renderer_skinning.luslh
    shaders/renderer_skinning_bindings.slang
    shaders/renderer_skinning_motion_bindings.slang
    shaders/renderer_lit_skinned.lusl
    shaders/renderer_compute_skinning.lusl
    shaders/renderer_motion.lusl
    shaders/renderer_clear_glass_view.luslh
    shaders/renderer_clear_glass.lusl
    shaders/renderer_clear_glass_background.lusl
    shaders/spatial_antialiasing.luslh
    shaders/renderer_antialiasing.lusl
    shaders/renderer_skin_blur.lusl
    shaders/renderer_dynamic_diffuse.slang
    shaders/renderer_screen_space_gi.lusl
    shaders/renderer_skin_composite.lusl
    shaders/renderer_point_neighbors.lusl
    shaders/renderer_script_writes.lusl
    shaders/renderer_script_sum.lusl
    shaders/renderer_light_transformer_encoder.lusl
    shaders/renderer_light_transformer_decoder.luslh
    shaders/renderer_light_transformer_decoder.lusl
    shaders/renderer_light_transformer_encoded_queries.lusl
    "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format/terrain_layer_layout.luslh"
    "${PROJECT_SOURCE_DIR}/modules/foundation/geometry/include/ludus/foundation/geometry/detail/point_search_layout.luslh"
    "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/detail/light_transformer_layout.luslh"
    "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/detail/light_transformer_encoder_layout.luslh"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")
set(lusl_layout_generator "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_lusl_layouts.py")
add_custom_target(ludus_generate_lusl_layouts
    COMMAND "${Python3_EXECUTABLE}" "${lusl_layout_generator}"
    COMMENT "Regenerating the LUSL views of shared layout headers"
    VERBATIM)
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(ludus_world_feature_doc_data EXCLUDE_FROM_ALL
        "${PROJECT_SOURCE_DIR}/tools/world-feature-docs/main.cpp")
    target_include_directories(ludus_world_feature_doc_data PRIVATE include)
    target_link_libraries(ludus_world_feature_doc_data PRIVATE Ludus::FoundationBase)
    ludus_apply_project_defaults(ludus_world_feature_doc_data)
    set(world_feature_docs_generator "${PROJECT_SOURCE_DIR}/scripts/python/generate_world_feature_docs.py")
    set(world_feature_guide "${PROJECT_SOURCE_DIR}/docs/development/render-graph-authoring.md")
    add_custom_target(ludus_generate_world_feature_docs
        COMMAND "${Python3_EXECUTABLE}" "${world_feature_docs_generator}"
            --tool "$<TARGET_FILE:ludus_world_feature_doc_data>" --guide "${world_feature_guide}"
        DEPENDS ludus_world_feature_doc_data
        COMMENT "Regenerating the render-graph guide's World features table"
        VERBATIM)
    if(LUDUS_BUILD_TESTS)
        set_target_properties(ludus_world_feature_doc_data PROPERTIES EXCLUDE_FROM_ALL FALSE)
        add_test(NAME world_feature_docs_current
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/python/generate_world_feature_docs.py"
                --tool "$<TARGET_FILE:ludus_world_feature_doc_data>" --guide "${world_feature_guide}" --check)
        set_tests_properties(world_feature_docs_current PROPERTIES LABELS "unit;renderer;generated-source" TIMEOUT 30)
    endif()
endif()

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_test(NAME lusl_layout_headers_current
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_lusl_layouts.py" --check)
    set_tests_properties(lusl_layout_headers_current PROPERTIES LABELS "unit;shader;tooling;generated-source" TIMEOUT 30)
    if(LUDUS_SLANG_COMPILER AND TARGET luslc)
        add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/lusl_layout" lusl_layout_probe)
    endif()
    # The consumer that the installed SDK builds (tests/sdk_consumer/renderer), against the source tree's targets.
    if(LUDUS_SLANG_COMPILER AND TARGET luslc AND TARGET ludus_render_script_staging AND NOT WIN32 AND
       (LUDUS_SPIRV_CROSS OR NOT APPLE))
        add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/external_inputs" external_inputs)
        add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/direction_proposals" direction_proposals)
    endif()
endif()
install(FILES shaders/wave_scene_layout.h shaders/wave_scene_queries.slang shaders/wave_connection_layout.h
    shaders/wave_connection.slang shaders/wave_field.slang shaders/wave_utd_edge.slang shaders/wave_sampling.slang shaders/wave_polarization.slang shaders/wave_edge_diffraction.slang shaders/wave_fraunhofer_diffraction.slang shaders/wave_relay.slang shaders/wave_reference_scene.slang
    shaders/spectral_sensor.slang shaders/spectral_sensor_layout.h shaders/wave_sampling_layout.h shaders/wave_polarization_layout.h DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")
install(FILES shaders/renderer_shadow_depth.slang DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")
# Terrain slice T2 static patches; Ludus::GraphicsTerrain binds it by its slot table.
install(FILES shaders/renderer_terrain_static.lusl DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")
install(FILES shaders/renderer_celestial_constants.h shaders/renderer_reference_sky_layout.h
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")
# LUSL L5d wave 2 keeps the Slang originals of the ported recipes beside them as differential
# oracles (config/lusl_migration.json). Compile them for target as baseline_<recipe>, beside the
# LUSL recipes, so the GPU suites compare the two programs' pixels on the same backend in one run.
function(ludus_compile_renderer_slang_baselines target)
    ludus_get_renderer_shader_roots(directory includes)
    foreach(recipe IN LISTS ARGN)
        # The four atmosphere recipes share one Slang original.
        string(REGEX REPLACE "^renderer_atmosphere_(transmittance|multiple|sky|display|cloud_shadow)$" "renderer_atmosphere"
            source "${recipe}")
        # The reduction is the second entry point of the reference kernel's original.
        string(REGEX REPLACE "^renderer_reference_reduce$" "renderer_reference" source "${source}")
        # The lit recipes' originals are renderer_lit.slang and its variant files; a shadow recipe uses the second
        # fragment.
        string(REGEX REPLACE "^(renderer_(lit|clustered|surface|clustered_surface|authored|clustered_authored|lit_debug|clustered_authored_debug))_shadow$"
            "\\1" source "${source}")
        if(recipe MATCHES "^renderer_(composite|overlay|material|flat)$")
            set(entries VERTEX vertexMain FRAGMENT fragmentMain)
        elseif(recipe MATCHES "^renderer_(shadow|output)$")
            set(entries VERTEX VertexMain FRAGMENT FragmentMain)
        elseif(recipe MATCHES "^renderer_(lit|clustered|surface|clustered_surface|authored|clustered_authored|lit_debug|clustered_authored_debug)$")
            set(entries VERTEX VertexMain FRAGMENT FragmentMain)
        elseif(recipe MATCHES "^renderer_(lit|clustered|surface|clustered_surface|authored|clustered_authored|lit_debug|clustered_authored_debug)_shadow$")
            set(entries VERTEX VertexMain FRAGMENT ShadowMain)
        elseif(recipe STREQUAL "renderer_gpu_preview_image")
            # Its recipe's fragment reads the colour buffer (recipes.json fragment_storage).
            set(entries VERTEX VertexMain FRAGMENT FragmentMain FRAGMENT_STORAGE)
        elseif(recipe STREQUAL "renderer_deferred_lighting")
            set(entries VERTEX DeferredVertexMain FRAGMENT DeferredLightingMain)
        elseif(recipe STREQUAL "renderer_atmosphere_deferred")
            # Its recipe's fragment reads storage (recipes.json fragment_storage), as do the skin resolves.
            set(entries VERTEX DeferredVertexMain FRAGMENT DeferredLightingMain FRAGMENT_STORAGE)
        elseif(recipe MATCHES "^renderer_(atmosphere_)?skin_deferred$")
            set(entries VERTEX DeferredVertexMain FRAGMENT DeferredSkinLightingMain FRAGMENT_STORAGE)
        elseif(recipe STREQUAL "renderer_deferred_depth")
            set(entries VERTEX DeferredVertexMain FRAGMENT DeferredDepthMain)
        elseif(recipe STREQUAL "renderer_grid")
            set(entries VERTEX GridVertexMain FRAGMENT GridFragmentMain)
        elseif(recipe STREQUAL "renderer_selection_mask")
            set(entries VERTEX MaskVertexMain FRAGMENT MaskFragmentMain)
        elseif(recipe STREQUAL "renderer_selection_outline")
            set(entries VERTEX EdgeVertexMain FRAGMENT EdgeFragmentMain)
        elseif(recipe STREQUAL "renderer_skin_blur")
            set(entries VERTEX DeferredVertexMain FRAGMENT SkinBlurMain)
        elseif(recipe STREQUAL "renderer_skin_composite")
            set(entries VERTEX DeferredVertexMain FRAGMENT SkinCompositeMain)
        elseif(recipe STREQUAL "renderer_atmosphere_transmittance")
            set(entries VERTEX DeferredVertexMain FRAGMENT AtmosphereTransmittanceMain)
        elseif(recipe STREQUAL "renderer_atmosphere_multiple")
            set(entries VERTEX DeferredVertexMain FRAGMENT AtmosphereMultipleMain)
        elseif(recipe STREQUAL "renderer_atmosphere_sky")
            set(entries VERTEX DeferredVertexMain FRAGMENT AtmosphereSkyMain)
        elseif(recipe STREQUAL "renderer_atmosphere_display")
            set(entries VERTEX DeferredVertexMain FRAGMENT AtmosphereDisplayMain)
        elseif(recipe STREQUAL "renderer_atmosphere_cloud_shadow")
            set(entries VERTEX DeferredVertexMain FRAGMENT AtmosphereCloudShadowMain)
        elseif(recipe MATCHES "^renderer_reference(_optical|_repeat_closest|_repeat_visibility|_permuted)?$")
            set(entries COMPUTE TraceMain DXIL_OUT_OF_LINE)
        elseif(recipe STREQUAL "renderer_reference_reduce")
            set(entries COMPUTE ReduceMain)
        elseif(recipe MATCHES "^renderer_(point_neighbors|light_transformer_(encoder|decoder|encoded_queries))$")
            set(entries COMPUTE ComputeMain)
        else()
            message(FATAL_ERROR "No Slang original kept for renderer recipe ${recipe}")
        endif()
        if(NOT entries MATCHES "^COMPUTE")
            list(PREPEND entries RASTER)
        endif()
        ludus_compile_shader(TARGET ${target} NAME baseline_${recipe} ${entries}
            SOURCE "${directory}/${source}.slang" INCLUDES ${includes})
    endforeach()
endfunction()

# Engine-owned default render graph: the RendererStatic static opaque profile the editor
# shows when a project has no graph of its own, and the read-only starting point a project
# copies when it customizes the renderer. Profiles follow the host device family, as the
# editor's cooked host fixture does. The configured package is published through a global
# property for the editor and installed read-only with the SDK.
# See docs/development/render-graph-authoring.md#start-customizing-the-renderer.
set(default_render_graph_source "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/default")
set(default_render_graph "${CMAKE_CURRENT_BINARY_DIR}/render_graphs/default")
set(default_render_graph_files
    main.lurender.json
    rasterize.lurender.json
    main.lushader.json
    main_shaders/color.lusl
    main_shaders/lighting.lusl
    main_shaders/depth.lusl
    main_shaders/geometry.lusl)
if(EMSCRIPTEN)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"wgsl\"]")
elseif(APPLE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\", \"wgsl\"]")
elseif(WIN32)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"dxil\"]")
else()
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\", \"wgsl\"]")
endif()
foreach(file IN LISTS default_render_graph_files)
    if(file STREQUAL "main.lushader.json")
        configure_file("${default_render_graph_source}/${file}.in" "${default_render_graph}/${file}" @ONLY)
    else()
        configure_file("${default_render_graph_source}/${file}" "${default_render_graph}/${file}" COPYONLY)
    endif()
endforeach()
set_property(GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_DIR "${default_render_graph}")
set_property(GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_FILES "${default_render_graph_files}")
install(DIRECTORY "${default_render_graph}/" DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/render-graphs/default")
# Adds the Linux default-thread-stack raiser (tests/software_vulkan_thread_stack.cpp) to a test executable.
# Every executable that runs reference-compute kernels on lavapipe calls it; elsewhere it does nothing.
function(ludus_add_software_vulkan_thread_stack target_name)
    if(TARGET ludus_software_vulkan_thread_stack)
        target_sources(${target_name} PRIVATE "$<TARGET_OBJECTS:ludus_software_vulkan_thread_stack>")
    endif()
endfunction()
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    # Independent Earth clear-sky quadrature shared by the CPU reference-sky and GPU atmosphere pixel tests.
    add_library(ludus_renderer_earth_sky_quadrature OBJECT tests/earth_sky_quadrature.cpp)
    target_link_libraries(ludus_renderer_earth_sky_quadrature PRIVATE Ludus::FoundationContainers Ludus::FoundationMath)
    ludus_apply_project_defaults(ludus_renderer_earth_sky_quadrature)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # lavapipe's compute workers take the default thread stack; the CI driver profile's unoptimized shader
        # frames outgrow glibc's 8 MiB default (see the source).
        add_library(ludus_software_vulkan_thread_stack OBJECT tests/software_vulkan_thread_stack.cpp)
        target_link_libraries(ludus_software_vulkan_thread_stack PRIVATE Ludus::FoundationBase)
        ludus_apply_project_defaults(ludus_software_vulkan_thread_stack)
    endif()
    # CPU test oracles compile once with the renderer's non-contracted arithmetic, so the
    # deterministic oracle tests and the GPU parity suites compare against the same objects.
    # A static archive lets each executable pull only the oracles it calls.
    add_library(ludus_renderer_test_oracles STATIC tests/guided_fg_oracle.cpp tests/one_more_vertex_oracle.cpp
        tests/wave_fft_reference.cpp
        tests/polygonal_light_sampling_oracle.cpp tests/shadow_occlusion_oracle.cpp
        tests/steinberg_physical_optics_oracle.cpp tests/scene_query_oracle.cpp
        tests/scene_query_case_checks.cpp tests/environment_sampling_checks.cpp tests/mixed_query_oracle.cpp
        tests/reference_path_replay.cpp tests/anisotropic_ltc_trial.cpp)
    target_link_libraries(ludus_renderer_test_oracles PUBLIC Ludus::GraphicsRenderer Ludus::FoundationContainers
        Ludus::FoundationMath PRIVATE Catch2::Catch2)
    target_include_directories(ludus_renderer_test_oracles PUBLIC "${PROJECT_SOURCE_DIR}/tests/sdk_consumer"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/mixed_query/main_shaders"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/environment_sampling/main_shaders"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_query_v2/main_shaders")
    ludus_enable_test_exceptions(ludus_renderer_test_oracles)
    target_compile_options(ludus_renderer_test_oracles PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    ludus_apply_project_defaults(ludus_renderer_test_oracles)
    # Scene compute passes of authored packages on the CPU. As in modules/graphics/render_graph_cpu, a CTest fixture
    # builds the kernels, because they need slangc, luslc and the host C++ compiler but nothing links them.
    if(LUDUS_SLANG_COMPILER AND TARGET luslc)
        add_executable(ludus_renderer_cpu_ray_tests tests/cpu_ray_tests.cpp)
        target_link_libraries(ludus_renderer_cpu_ray_tests PRIVATE ludus_renderer_test_oracles Ludus::GraphicsRenderer
            ludus_render_graph_cpu_kernel_library Ludus::FoundationContainers Ludus::FoundationMath
            Ludus::FoundationThreading Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_renderer_cpu_ray_tests)
        ludus_enable_test_exceptions(ludus_renderer_cpu_ray_tests)
        add_dependencies(ludus_renderer_cpu_ray_tests luslc)
        ludus_require_python("CPU ray pass tests")
        set(cpu_ray_helper "${CMAKE_CURRENT_BINARY_DIR}/cpu-ray-helper")
        set(cpu_ray_kernels "${CMAKE_CURRENT_BINARY_DIR}/cpu-ray-kernels")
        _ludus_stage_render_graph_helpers("${cpu_ray_helper}")
        add_test(NAME ludus_renderer_cpu_ray_kernels
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_cpu_ray_kernels.py"
                --compiler "${LUDUS_SLANG_COMPILER}" --luslc "$<TARGET_FILE:luslc>" --helper "${cpu_ray_helper}"
                --output "${cpu_ray_kernels}")
        set_tests_properties(ludus_renderer_cpu_ray_kernels PROPERTIES LABELS "unit;renderer;render-graph" TIMEOUT 600
            FIXTURES_SETUP ludus_renderer_cpu_ray_kernels)
        add_test(NAME ludus_renderer_cpu_ray_tests COMMAND ludus_renderer_cpu_ray_tests)
        set_tests_properties(ludus_renderer_cpu_ray_tests PROPERTIES LABELS "unit;renderer;render-graph" TIMEOUT 300
            FIXTURES_REQUIRED ludus_renderer_cpu_ray_kernels
            ENVIRONMENT "LUDUS_CPU_KERNEL_DIRECTORY=${cpu_ray_kernels}")
    endif()
    add_executable(ludus_metropolis_tests tests/metropolis_tests.cpp ../../foundation/math/tests/metropolis_tests.cpp)
    target_link_libraries(ludus_metropolis_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationContainers Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_metropolis_tests)
    ludus_enable_test_exceptions(ludus_metropolis_tests)
    add_test(NAME ludus_metropolis_tests COMMAND ludus_metropolis_tests)
    add_executable(ludus_one_more_vertex_oracle_tests tests/one_more_vertex_oracle_tests.cpp)
    target_link_libraries(ludus_one_more_vertex_oracle_tests PRIVATE ludus_renderer_test_oracles Ludus::GraphicsRenderer
        Ludus::FoundationContainers Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_one_more_vertex_oracle_tests)
    ludus_enable_test_exceptions(ludus_one_more_vertex_oracle_tests)
    add_test(NAME ludus_one_more_vertex_oracle_tests COMMAND ludus_one_more_vertex_oracle_tests)
    # Difficult-lighting target study (REF5): one device-free library shared by its control tests and the manual
    # measurement tool. The tool is not a CTest case.
    add_library(ludus_reference_target_study_support STATIC tests/reference_target_study.cpp)
    target_link_libraries(ludus_reference_target_study_support PUBLIC Ludus::GraphicsRenderer Ludus::Resources
        Ludus::FoundationContainers Ludus::FoundationMath PRIVATE Ludus::FoundationThreading)
    target_compile_options(ludus_reference_target_study_support PRIVATE
        $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    ludus_apply_project_defaults(ludus_reference_target_study_support)
    add_executable(ludus_reference_target_study tests/reference_target_study_main.cpp)
    target_link_libraries(ludus_reference_target_study PRIVATE ludus_reference_target_study_support Ludus::Content
        Ludus::FoundationFilesystem Ludus::FoundationParsingJson Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_reference_target_study)
    add_executable(ludus_reference_target_study_tests tests/reference_target_study_tests.cpp)
    target_link_libraries(ludus_reference_target_study_tests PRIVATE ludus_reference_target_study_support
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_reference_target_study_tests)
    ludus_enable_test_exceptions(ludus_reference_target_study_tests)
    add_test(NAME ludus_reference_target_study_tests COMMAND ludus_reference_target_study_tests)
    # Direct reference backend objects satisfy the RHI archive's backend symbols before
    # its native device objects are considered. Production renderer/RHI sources compile once.
    add_executable(ludus_renderer_tests
        tests/graph_executors_tests.cpp
        tests/graph_schedule_tests.cpp
        tests/graph_placement_tests.cpp
        tests/graph_transfer_tests.cpp
        tests/graph_frame_tests.cpp
        tests/renderer_tests.cpp
        tests/world_grid_tests.cpp
        tests/tone_mapping_tests.cpp
        tests/lit_diffuse_transmission_tests.cpp
        tests/views_tests.cpp
        tests/static_lighting_tests.cpp
        tests/static_lighting_corners_tests.cpp
        tests/render_graph_tests.cpp
        tests/scene_participation_tests.cpp
        tests/render_graph_capture_tiles_tests.cpp
        tests/render_graph_ray_path_decode_tests.cpp
        tests/render_graph_activation_tests.cpp
        tests/render_graph_pool_tests.cpp
        tests/result_readback_tests.cpp
        tests/scene_shader_tests.cpp
        tests/environment_sampling_table_tests.cpp
        tests/scene_query_oracle_tests.cpp
        tests/analytic_surface_tests.cpp tests/bounded_field_tests.cpp tests/voxel_query_tests.cpp tests/voxel_bounds_tests.cpp
        tests/scene_edge_hit_tests.cpp
        tests/scene_edge_visibility_tests.cpp
        tests/virtual_detector_tests.cpp
        tests/planar_mask_tests.cpp
        tests/optical_slice_tests.cpp
        tests/measurement_tests.cpp
        tests/single_slit_visibility_tests.cpp
        tests/reference_emitter_selection_tests.cpp
        tests/reference_path_trace_tests.cpp
        tests/reference_hdr_capture_tests.cpp
        tests/ltc_table_tests.cpp
        tests/reference_light_sampling_tests.cpp
        tests/raster_mesh_lights_tests.cpp
        tests/terrain_normals_tests.cpp
        tests/mesh_ranges_tests.cpp
        tests/mesh_changes_tests.cpp
        tests/terrain_levels_tests.cpp
        tests/raster_mesh_light_grid_tests.cpp
        tests/raster_mesh_light_shadows_tests.cpp
        tests/reference_bvh_tests.cpp
        tests/reference_skin_exit_reuse_tests.cpp
        tests/reference_subsurface_slab_tests.cpp
        tests/polygonal_light_sampling_oracle_tests.cpp
        tests/steinberg_physical_optics_oracle_tests.cpp
        tests/guided_fg_oracle_tests.cpp
        tests/shadow_occlusion_oracle_tests.cpp
        tests/texture_mip_chain_tests.cpp
        tests/wave_tracing_tests.cpp
        tests/wave_camera_aperture_tests.cpp
        tests/wave_scene_queries_tests.cpp
        tests/wave_fft_tests.cpp
        tests/wave_edge_diffraction_tests.cpp
        tests/wave_sampling_tests.cpp
        tests/wave_polarization_tests.cpp
        tests/wave_birefringent_plate_tests.cpp
        tests/wave_elliptical_polarization_tests.cpp
        tests/wave_fraunhofer_diffraction_tests.cpp
        tests/wave_relay_tests.cpp
        tests/wave_astigmatism_tests.cpp
        tests/wave_distant_source_tests.cpp
        tests/wave_multiple_diffraction_tests.cpp
        tests/atmosphere_environment_tests.cpp
        tests/world_feature_tests.cpp
        tests/dynamic_ray_scene_tests.cpp
        tests/skinning_tests.cpp
        tests/foliage_wind_tests.cpp
        "$<TARGET_OBJECTS:ludus_renderer_earth_sky_quadrature>"
    )
    target_include_directories(ludus_renderer_tests PRIVATE ../rhi/src ../rhi/tests "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_link_libraries(ludus_renderer_tests PRIVATE Ludus::GameplayPhysics Ludus::GraphicsRenderer Ludus::GraphicsTerrain ludus_rhi_reference_backend ludus_rhi_reference_device
        ludus_renderer_test_oracles
        Ludus::FoundationStrings Ludus::FoundationContainers Ludus::FoundationThreadingProfiling
        Ludus::FoundationTime Ludus::Resources Ludus::FoundationHash Ludus::FoundationParsingJson Ludus::SceneSource ludus_test_files
        Catch2::Catch2WithMain)
    target_compile_options(ludus_renderer_tests PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    # The skin exit reuse study reads the engine's character bust.
    target_compile_definitions(ludus_renderer_tests PRIVATE LUDUS_TEST_SCENES_DIR="${PROJECT_SOURCE_DIR}/tests/scenes")
    # The scene query v2, checked edge and edge visibility fixtures' case tables and scene constants
    # (scene_query_cases.h, edge_hit_cases.h, edge_visibility_cases.luslh).
    target_include_directories(ludus_renderer_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_query_v2/main_shaders"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/edge_hit/main_shaders"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/edge_visibility/main_shaders"
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/single_slit_visibility/main_shaders")
    ludus_apply_project_defaults(ludus_renderer_tests)
    ludus_enable_test_exceptions(ludus_renderer_tests)
    # This case matches the reference backend's reported API to the SDR composite's native artifact.
    if(LUDUS_SLANG_COMPILER AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
        target_compile_definitions(ludus_renderer_tests PRIVATE LUDUS_RENDERER_TEST_SDR_COMPOSITE_NATIVE=1)
    endif()
    add_executable(ludus_reference_material_tests tests/reference_material_tests.cpp
        tests/reference_multiple_scattering_tests.cpp tests/raster_ggx_trial_tests.cpp
        tests/hair_card_tests.cpp tests/skin_diffusion_tests.cpp)
    target_link_libraries(ludus_reference_material_tests PRIVATE ludus_renderer_test_oracles Ludus::GraphicsRenderer Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_reference_material_tests)
    ludus_enable_test_exceptions(ludus_reference_material_tests)
    add_test(NAME ludus_reference_material_tests COMMAND ludus_reference_material_tests)
    set_tests_properties(ludus_reference_material_tests PROPERTIES LABELS "unit;renderer;build-contract")

    # Evaluated screens as World Data elements, checked against visibility without a device (#4217).
    add_executable(ludus_world_boundary_tests tests/world_boundary_tests.cpp)
    target_include_directories(ludus_world_boundary_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_link_libraries(ludus_world_boundary_tests PRIVATE Ludus::WorldBoundaries Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_boundary_tests)
    ludus_enable_test_exceptions(ludus_world_boundary_tests)
    add_test(NAME ludus_world_boundary_tests COMMAND ludus_world_boundary_tests)
    set_tests_properties(ludus_world_boundary_tests PROPERTIES LABELS "unit;renderer" TIMEOUT 60)

    add_executable(ludus_reference_fiber_tests tests/reference_fiber_tests.cpp)
    target_link_libraries(ludus_reference_fiber_tests PRIVATE Ludus::GraphicsRenderer Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_reference_fiber_tests)
    ludus_enable_test_exceptions(ludus_reference_fiber_tests)
    add_test(NAME ludus_reference_fiber_tests COMMAND ludus_reference_fiber_tests "[reference-fiber]~[gpu]")
    set_tests_properties(ludus_reference_fiber_tests PROPERTIES LABELS "unit;renderer")

    if(TARGET ludus_scene_cook AND NOT EMSCRIPTEN AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        add_executable(ludus_strand_proxy_preflight_tests tests/strand_proxy_preflight_tests.cpp)
        target_include_directories(ludus_strand_proxy_preflight_tests PRIVATE
            include "${PROJECT_SOURCE_DIR}/modules/content/scene_cook/src")
        target_link_libraries(ludus_strand_proxy_preflight_tests PRIVATE
            Ludus::SceneCook Ludus::SceneFormat Ludus::GraphicsRenderer Ludus::FoundationMath Ludus::FoundationTime Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_strand_proxy_preflight_tests)
        ludus_enable_test_exceptions(ludus_strand_proxy_preflight_tests)
        add_test(NAME ludus_strand_proxy_preflight_tests COMMAND ludus_strand_proxy_preflight_tests)
        set_tests_properties(ludus_strand_proxy_preflight_tests PROPERTIES LABELS "unit;renderer")
    endif()
    add_test(NAME ludus_renderer_tests COMMAND ludus_renderer_tests)
    set_tests_properties(ludus_renderer_tests PROPERTIES LABELS "unit;renderer;build-contract")
    if(NOT EMSCRIPTEN AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        add_executable(ludus_graph_transfer_device_tests tests/graph_transfer_device_tests.cpp)
        target_link_libraries(ludus_graph_transfer_device_tests PRIVATE
            Ludus::GraphicsRenderer Ludus::FoundationTime Ludus::FoundationThreading Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_graph_transfer_device_tests)
        ludus_enable_test_exceptions(ludus_graph_transfer_device_tests)
        ludus_add_software_vulkan_thread_stack(ludus_graph_transfer_device_tests)
        if(WIN32)
            ludus_configure_win32_target(ludus_graph_transfer_device_tests)
            ludus_attach_d3d12_agility(ludus_graph_transfer_device_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
                "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
        endif()
        add_test(NAME ludus_graph_transfer_device_tests COMMAND ludus_graph_transfer_device_tests "[graph-transfer]")
        set_tests_properties(ludus_graph_transfer_device_tests PROPERTIES
            LABELS "gpu;renderer" TIMEOUT 120 SKIP_RETURN_CODE 4)
    endif()
    # Native captures of every admitted optical combination, decoded by the offline tools.
    set(reference_hdr_tools reference-hdr compare-render)
    if(EMSCRIPTEN)
        set(reference_hdr_tools)
    endif()
    foreach(tool IN LISTS reference_hdr_tools)
        add_test(NAME "ludus_reference_hdr_${tool}"
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/python/check_reference_hdr.py" "${tool}"
                --test-binary "$<TARGET_FILE:ludus_renderer_tests>")
        set_tests_properties("ludus_reference_hdr_${tool}" PROPERTIES
            LABELS "unit;renderer;tooling" SKIP_RETURN_CODE 77 TIMEOUT 120)
    endforeach()
endif()
# Uses the threading benchmark switch: static-lighting bake timing against the serial executor.
if(LUDUS_BUILD_THREADING_BENCHMARK AND NOT EMSCRIPTEN)
    add_executable(ludus_static_lighting_benchmark tests/static_lighting_benchmark.cpp)
    target_link_libraries(ludus_static_lighting_benchmark PRIVATE
        Ludus::GraphicsRenderer Ludus::FoundationContainers Ludus::FoundationThreadingProfiling Ludus::FoundationTime Ludus::Resources)
    ludus_apply_project_defaults(ludus_static_lighting_benchmark)
endif()
# The monolithic reference kernel takes 111 s even with Mesa's bounded-JIT CI profile.
# Share the cold capture and per-case budgets with the editor's reference tests.
set(renderer_test_reference_cold_gpu_timeout_seconds 180)
if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    if(LUDUS_SLANG_COMPILER AND (NOT WIN32 OR (CMAKE_HOST_WIN32 AND LUDUS_DXC_DIRECTORY)))
        # Catch2's installed discovery helpers also ship with the Conan package, whose
        # generated Catch2_DIR points at CMakeDeps instead of that installation.
        set(catch_discovery_hints "${Catch2_DIR}")
        foreach(directory IN LISTS Catch2_INCLUDE_DIRS)
            list(APPEND catch_discovery_hints "${directory}/../lib/cmake/Catch2")
        endforeach()
        find_file(catch_discovery_module Catch.cmake HINTS ${catch_discovery_hints} NO_DEFAULT_PATH NO_CACHE)
        ludus_require_file("${catch_discovery_module}" "GPU correctness test discovery"
            "Restore the pinned Catch2 package with ./init.sh --cli, then rerun CMake.")
        include("${catch_discovery_module}")
    endif()
    # Software-adapter shader preparation belongs to correctness qualification.
    # Sanitizer allocation interception also affects the driver's compiler;
    # give that cold work room without changing warm-frame or numerical checks.
    set(renderer_test_cold_gpu_timeout_seconds 120)
    set(renderer_test_case_timeout_seconds 300)
    if(LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN)
        # Hosted runners differ by up to three times on the same case. Batch 52253218714 spent 300 s on the
        # first Guided FG sample, in a case that took 148 s in total one batch earlier.
        set(renderer_test_cold_gpu_timeout_seconds 600)
        set(renderer_test_reference_cold_gpu_timeout_seconds 300)
        set(renderer_test_case_timeout_seconds 900)
    endif()
    set_source_files_properties(tests/render_graph_dxil_tests.cpp tests/render_graph_ray_tests.cpp tests/directional_near_render_tests.cpp
        tests/large_world_sky_tests.cpp tests/render_graph_default_render_tests.cpp tests/render_graph_depth_separation_tests.cpp
        tests/render_graph_atmosphere_render_tests.cpp tests/render_graph_cloud_validation_tests.cpp tests/render_graph_fog_tests.cpp
        tests/render_graph_atmosphere_environment_tests.cpp
        tests/render_graph_voxel_cloud_tests.cpp tests/wave_tracing_graph_tests.cpp
        tests/work_item_records.cpp tests/render_graph_mixed_query_tests.cpp tests/render_graph_virtual_detector_tests.cpp
        tests/render_graph_planar_mask_tests.cpp
        tests/render_graph_edge_hit_tests.cpp
        tests/render_graph_edge_visibility_tests.cpp tests/render_graph_edge_record_tests.cpp
        tests/render_graph_single_slit_visibility_tests.cpp
        PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    set_target_properties(ludus_graphics_renderer PROPERTIES
        LUDUS_REFERENCE_TEST_CASE_TIMEOUT_SECONDS "${renderer_test_case_timeout_seconds}")
endif()
set_target_properties(ludus_graphics_renderer PROPERTIES
    LUDUS_REFERENCE_TEST_COLD_TIMEOUT_SECONDS "${renderer_test_reference_cold_gpu_timeout_seconds}")
if(LUDUS_BUILD_TESTS AND LUDUS_SLANG_COMPILER AND
   ((CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_SPIRV_VALIDATOR) OR (WIN32 AND CMAKE_HOST_WIN32 AND LUDUS_DXC_DIRECTORY)))
    add_executable(ludus_native_float64_tests tests/native_float64_tests.cpp)
    target_link_libraries(ludus_native_float64_tests PRIVATE Ludus::GraphicsRhi Ludus::FoundationMath
        Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_native_float64_tests)
    ludus_enable_test_exceptions(ludus_native_float64_tests)
    target_compile_definitions(ludus_native_float64_tests PRIVATE
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_reference_cold_gpu_timeout_seconds}")
    if(WIN32)
        ludus_configure_win32_target(ludus_native_float64_tests)
        ludus_attach_d3d12_agility(ludus_native_float64_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
        # The hosted runners' system WARP removes the device when a shader takes a float64 phase, exponential or
        # polar form; the packaged 1.0.23 runs them. It has its own directory, because every executable beside a
        # WARP folder loads it.
        set_target_properties(ludus_native_float64_tests PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native-float64")
        ludus_attach_d3d12_warp(ludus_native_float64_tests)
    endif()
    ludus_add_software_vulkan_thread_stack(ludus_native_float64_tests)
    ludus_compile_shader(TARGET ludus_native_float64_tests NAME native_float64 NATIVE_FLOAT64
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_float64.lusl" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/complex.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/math.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_float64_layout.h")
    add_test(NAME ludus_native_float64 COMMAND ludus_native_float64_tests "[reference-compute]")
    set_tests_properties(ludus_native_float64 PROPERTIES
        SKIP_RETURN_CODE 4 LABELS "renderer;gpu;reference-compute" TIMEOUT "${renderer_test_case_timeout_seconds}")
endif()
if(TARGET ludus_graph_transfer_device_tests AND LUDUS_SLANG_COMPILER AND TARGET luslc AND
   ((CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_SPIRV_VALIDATOR) OR (APPLE AND LUDUS_SPIRV_CROSS) OR
    (WIN32 AND CMAKE_HOST_WIN32 AND LUDUS_DXC_DIRECTORY)))
    target_sources(ludus_graph_transfer_device_tests PRIVATE tests/graph_frame_device_tests.cpp
        tests/graph_qualification_tests.cpp)
    target_compile_definitions(ludus_graph_transfer_device_tests PRIVATE
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_reference_cold_gpu_timeout_seconds}")
    foreach(kernel IN ITEMS graph_visibility graph_output graph_aperture graph_ray)
        ludus_compile_shader(TARGET ludus_graph_transfer_device_tests NAME ${kernel}
            SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/${kernel}.lusl" COMPUTE ComputeMain)
    endforeach()
    add_test(NAME ludus_graph_frame_device_tests COMMAND ludus_graph_transfer_device_tests "[graph-frame]")
    add_test(NAME ludus_graph_fork_device_tests COMMAND ludus_graph_transfer_device_tests "[graph-fork]")
    add_test(NAME ludus_graph_qualification_tests COMMAND ludus_graph_transfer_device_tests "[graph-qualification]")
    set_tests_properties(ludus_graph_qualification_tests PROPERTIES
        SKIP_RETURN_CODE 4 LABELS "renderer;gpu;reference-compute" TIMEOUT "${renderer_test_case_timeout_seconds}")
    set_tests_properties(ludus_graph_frame_device_tests ludus_graph_fork_device_tests PROPERTIES
        SKIP_RETURN_CODE 4 LABELS "renderer;gpu" TIMEOUT "${renderer_test_case_timeout_seconds}")
endif()
if(TARGET ludus_reference_fiber_tests AND LUDUS_SLANG_COMPILER AND
   ((CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_SPIRV_VALIDATOR) OR (APPLE AND LUDUS_SPIRV_CROSS)))
    target_sources(ludus_reference_fiber_tests PRIVATE tests/reference_fiber_gpu_tests.cpp tests/reference_strand_capture_tests.cpp)
    ludus_compile_renderer_shaders(TARGET ludus_reference_fiber_tests SHADERS
        renderer_flat renderer_reference_strand renderer_reference_reduce)
    target_link_libraries(ludus_reference_fiber_tests PRIVATE Ludus::FoundationTime Ludus::FoundationThreading)
    target_compile_definitions(ludus_reference_fiber_tests PRIVATE
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_reference_cold_gpu_timeout_seconds}")
    ludus_add_software_vulkan_thread_stack(ludus_reference_fiber_tests)
    ludus_compile_shader(TARGET ludus_reference_fiber_tests NAME reference_fiber_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_fiber_parity.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/reference_fiber.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/reference_fiber_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_fiber_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_fiber_bundle_fixture.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_fiber_bundle_layout.h")
    ludus_compile_shader(TARGET ludus_reference_fiber_tests NAME reference_strand_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_strand_parity.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/reference_strand_intersection.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/reference_strand_scene.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ray_bvh_box.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/reference_strand_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_fiber_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_strand_parity_layout.h")
    add_test(NAME ludus_reference_fiber_compute COMMAND ludus_reference_fiber_tests "[reference-compute]")
    set_tests_properties(ludus_reference_fiber_compute PROPERTIES
        LABELS "renderer;gpu;reference-compute" TIMEOUT "${renderer_test_case_timeout_seconds}")
endif()
if(TARGET ludus_rhi_render_tests AND NOT WIN32)
    add_executable(ludus_static_cluster_tests tests/static_cluster_tests.cpp)
    target_include_directories(ludus_static_cluster_tests PRIVATE ../rhi/src)
    target_link_libraries(ludus_static_cluster_tests PRIVATE Ludus::GraphicsRenderer Ludus::WorldCellCook
        Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_static_cluster_tests)
    ludus_enable_test_exceptions(ludus_static_cluster_tests)
    ludus_compile_renderer_shaders(TARGET ludus_static_cluster_tests SHADERS renderer_flat)
    add_test(NAME ludus_static_cluster_pixels COMMAND ludus_static_cluster_tests)
    set_tests_properties(ludus_static_cluster_pixels PROPERTIES LABELS "renderer;gpu;world" TIMEOUT 60)

    add_executable(ludus_renderer_sdr_tests tests/sdr_compositor_tests.cpp)
    target_link_libraries(ludus_renderer_sdr_tests PRIVATE Ludus::GraphicsRenderer
        Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_renderer_sdr_tests)
    ludus_enable_test_exceptions(ludus_renderer_sdr_tests)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_sdr_tests SHADERS renderer_flat renderer_composite)
    add_test(NAME ludus_renderer_sdr_pixels COMMAND ludus_renderer_sdr_tests)
    set_tests_properties(ludus_renderer_sdr_pixels PROPERTIES LABELS "renderer;gpu" TIMEOUT 60)
endif()

# The Windows raster closure uses ludus_render_graph_dxil_tests below.
# The complete renderer oracle suite also needs translated reference kernels.
if(TARGET ludus_rhi_render_tests AND NOT WIN32)
    target_sources(ludus_reference_material_tests PRIVATE tests/raster_ggx_trial_gpu_tests.cpp)
    set_source_files_properties(tests/raster_ggx_trial_gpu_tests.cpp PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    target_link_libraries(ludus_reference_material_tests PRIVATE Ludus::FoundationThreading Ludus::FoundationTime)
    foreach(variant IN ITEMS baseline compensated)
        if(variant STREQUAL "compensated")
            set(trial_define LUDUS_RASTER_GGX_TRIAL=1)
        else()
            set(trial_define LUDUS_RASTER_GGX_TRIAL=0)
        endif()
        ludus_compile_shader(TARGET ludus_reference_material_tests NAME "raster_ggx_trial_${variant}"
            SOURCE tests/raster_ggx_trial.slang VERTEX VertexMain FRAGMENT FragmentMain RASTER FRAGMENT_STORAGE
            DEFINES "${trial_define}" INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
            "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders"
            DEPENDS shaders/ggx_albedo_table.slang shaders/ggx_albedo_table_layout.h)
    endforeach()
    foreach(variant IN ITEMS 0 1)
        ludus_compile_shader(TARGET ludus_reference_material_tests NAME "brush_ltc_${variant}"
            SOURCE tests/anisotropic_ltc_trial.lusl VERTEX VertexMain FRAGMENT FragmentMain RASTER FRAGMENT_STORAGE
            DEFINES LUDUS_LTC_TABLE_BINDING=0 "LUDUS_BRUSH_FIT=${variant}"
            INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
            "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders"
            DEPENDS shaders/ltc_table.slang shaders/ltc_table_layout.h
            "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/projected_solid_angle.slang")
    endforeach()
    # The four-pass authored wave graph spends more than 120 s in cold lavapipe LLVM compilation.
    set(renderer_test_scene_cold_gpu_timeout_seconds 300)
    set(renderer_test_template_timeout_seconds 600)
    # Hosted macOS ran ludus_renderer_pixels and ludus_renderer_graph_pixels for 40-44 s in
    # batches 45442382423 and 45488434151, then 58.2 s and 58.8 s of the former 60 s limit
    # (batch 45514906937) with no renderer change; the same run was slow throughout.
    set(renderer_test_raster_timeout_seconds 120)
    if(LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN)
        set(renderer_test_scene_cold_gpu_timeout_seconds ${renderer_test_cold_gpu_timeout_seconds})
        set(renderer_test_template_timeout_seconds ${renderer_test_case_timeout_seconds})
        set(renderer_test_raster_timeout_seconds 180)
    endif()
    # Lavapipe was still compiling or executing the first wave parity dispatch at the 120 s deadline.
    set_source_files_properties(tests/reference_compute_tests.cpp tests/render_graph_clear_glass_tests.cpp
        tests/wave_tracing_parity_tests.cpp
        tests/gpu_random_tests.cpp tests/metropolis_parity_tests.cpp tests/orthonormal_basis_gpu_tests.cpp tests/aperture_gpu_tests.cpp tests/anisotropic_ggx_gpu_tests.cpp
        tests/anisotropic_frame_gpu_tests.cpp tests/restir_selection_tests.cpp tests/wave_polarization_sweep_gpu_tests.cpp
        tests/hybrid_shadow_tests.cpp tests/hybrid_area_shadow_tests.cpp tests/hybrid_reflection_tests.cpp tests/hybrid_indirect_diffuse_tests.cpp
        PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_reference_cold_gpu_timeout_seconds}")
    set_source_files_properties(tests/wave_scene_graph_tests.cpp PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_scene_cold_gpu_timeout_seconds}")
    add_executable(ludus_renderer_render_tests tests/render_tests.cpp tests/denoising_tests.cpp tests/gpu_preview_tests.cpp tests/ray_opacity_tests.cpp tests/visibility_tests.cpp tests/reference_compute_tests.cpp tests/reference_light_sampling_benchmark.cpp tests/gpu_random_tests.cpp tests/projected_solid_angle_parity_tests.cpp tests/power_cdf_parity_tests.cpp tests/ris_projected_solid_angle_weight_tests.cpp tests/reference_light_sampling_parity_tests.cpp tests/polygonal_light_sampling_parity_tests.cpp tests/slice_sampling_luminaire_estimator_tests.cpp tests/metropolis_parity_tests.cpp tests/steinberg_physical_optics_parity_tests.cpp tests/wave_polarization_parity_tests.cpp tests/restir_selection_tests.cpp tests/pairwise_reuse_tests.cpp tests/guided_fg_parity_tests.cpp tests/authored_tests.cpp tests/terrain_layers_render_tests.cpp tests/terrain_layers_oracle.cpp tests/render_graph_render_tests.cpp tests/directional_near_render_tests.cpp tests/render_graph_default_render_tests.cpp tests/render_graph_depth_precision_render_tests.cpp tests/render_graph_atmosphere_render_tests.cpp tests/render_graph_hair_card_render_tests.cpp tests/render_graph_skin_render_tests.cpp tests/render_graph_reload_render_tests.cpp tests/render_graph_pool_render_tests.cpp tests/render_graph_ordered_render_tests.cpp tests/render_graph_merge_render_tests.cpp tests/selection_outline_render_tests.cpp
        tests/render_graph_depth_separation_tests.cpp
        tests/hybrid_shadow_tests.cpp tests/hybrid_area_shadow_tests.cpp tests/hybrid_reflection_tests.cpp tests/hybrid_indirect_diffuse_tests.cpp)
    target_sources(ludus_renderer_render_tests PRIVATE tests/overlay_stroke_render_tests.cpp tests/overlay_page_render_tests.cpp tests/raster_clear_coat_tests.cpp
        tests/lit_diffuse_transmission_gpu_tests.cpp)
    set_source_files_properties(tests/gpu_preview_tests.cpp tests/raster_clear_coat_tests.cpp tests/lit_diffuse_transmission_gpu_tests.cpp
        PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    target_sources(ludus_renderer_render_tests PRIVATE tests/render_graph_clear_glass_tests.cpp tests/wave_tracing_parity_tests.cpp
        tests/large_world_sky_tests.cpp tests/render_graph_cloud_validation_tests.cpp tests/render_graph_fog_tests.cpp tests/render_graph_voxel_cloud_tests.cpp
        tests/render_graph_atmosphere_environment_tests.cpp)
    ludus_add_software_vulkan_thread_stack(ludus_renderer_render_tests)
    target_sources(ludus_renderer_render_tests PRIVATE tests/viewport_antialiasing_coverage_tests.cpp
        "$<TARGET_OBJECTS:ludus_renderer_earth_sky_quadrature>")
    target_include_directories(ludus_renderer_render_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/support" ../rhi/src "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_sources(ludus_renderer_render_tests PRIVATE tests/foliage_render_tests.cpp tests/foliage_sweep.cpp)
    target_include_directories(ludus_renderer_render_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/content/foliage_cook/tests")
    target_link_libraries(ludus_renderer_render_tests PRIVATE Ludus::FoliageCook)
    target_link_libraries(ludus_renderer_render_tests PRIVATE ludus_renderer_test_oracles ludus_test_files Ludus::FoundationThreading Ludus::GraphicsRenderer Ludus::GraphicsText Ludus::FoundationMath Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_renderer_render_tests)
    ludus_enable_test_exceptions(ludus_renderer_render_tests)
    if(APPLE)
        target_compile_definitions(ludus_renderer_render_tests PRIVATE LUDUS_TEST_METAL=1)
    endif()
    # Test-only kernel exercising FoundationMath's shader addressed-random port;
    # shared with the WebGPU browser fixture in tests/sdk_consumer.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME random_parity
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/random_parity.slang" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders" "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        DEPENDS "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/multiple_importance.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/complex.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/double_float.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/ray_triangle.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/wave_polarization.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/wave_field.slang")
    if(APPLE AND LUDUS_SPIRV_CROSS)
        add_subdirectory(tests/lusl_textures)
    endif()
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME raster_eye_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/raster_eye_parity.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/renderer_eye.slang")
    # Test-only kernel comparing FoundationMath's shader projected solid angle sampling with C++.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME projected_solid_angle_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/projected_solid_angle_parity.slang" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders")
    # Test-only kernel comparing the shader lookup of the generated LTC table with src/ltc_table.cpp.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME ltc_table_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/ltc_table_parity.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table_layout.h")
    # Test-only kernel comparing FoundationMath's shader linearly transformed cosines with C++.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME linearly_transformed_cosine_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/linearly_transformed_cosine_parity.slang" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders")
    # Test-only kernel comparing the public power-CDF scene accessors with the CPU reference.
    ludus_get_renderer_shader_roots(renderer_shader_directory renderer_shader_includes)
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME power_cdf_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/power_cdf_parity.slang" COMPUTE PowerCdfParityMain
        INCLUDES "${renderer_shader_directory}" ${renderer_shader_includes}
        DEPENDS "${renderer_shader_directory}/renderer_gpu_preview.slang" "${renderer_shader_directory}/scene_shader.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/power_cdf_parity_layout.h")
    # Test-only kernel running the ris-projected-solid-angle template's scene-independent MIS weights.
    set(ris_projected_solid_angle_shaders
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ris_projected_solid_angle_slang_oracle/main_shaders")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME ris_projected_solid_angle_weights
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/ris_projected_solid_angle_weights.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${ris_projected_solid_angle_shaders}"
        DEPENDS "${ris_projected_solid_angle_shaders}/projected_solid_angle_light.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/multiple_importance.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/ris_projected_solid_angle_weights_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table_layout.h")
    # The same template functions for receivers viewed from below their shading horizon (Peters 2021, section 6.1).
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME ris_projected_solid_angle_clipped_receivers
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/ris_projected_solid_angle_clipped_receivers.slang"
        COMPUTE ClippedReceiverMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${ris_projected_solid_angle_shaders}"
        DEPENDS "${ris_projected_solid_angle_shaders}/projected_solid_angle_light.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/ris_projected_solid_angle_weights_layout.h"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/shading_normal.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table_layout.h")
    # Test-only kernel comparing the GPU-compute reference's resampled light pieces with src/reference_light_sampling.cpp.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME reference_light_sampling_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_light_sampling_parity.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/reference_light_sampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_light_sampling_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/renderer_reference_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ltc_table_layout.h")
    # Test-only kernel running the polygonal-light-sampling template's estimators against the CPU oracle.
    set(polygonal_light_sampling_shaders
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/polygonal_light_sampling_slang_oracle/main_shaders")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME polygonal_light_sampling_estimators
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/polygonal_light_sampling_estimators.slang" COMPUTE PolygonalLightEstimatorsMain
        INCLUDES "${renderer_shader_directory}" ${renderer_shader_includes} "${polygonal_light_sampling_shaders}"
        DEPENDS "${polygonal_light_sampling_shaders}/polygonal_light.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/polygonal_light_sampling_estimators_layout.h"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/shading_normal.slang"
                "${renderer_shader_directory}/renderer_gpu_preview.slang" "${renderer_shader_directory}/scene_shader.slang"
                "${renderer_shader_directory}/ltc_table.slang" "${renderer_shader_directory}/ltc_table_layout.h")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME metropolis_parity SOFTWARE_RAY_QUERIES
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/metropolis_parity.slang" COMPUTE MetropolisParityMain
        INCLUDES "${renderer_shader_directory}" ${renderer_shader_includes}
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/rao_blackwell_mh_slang_oracle/main_shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/metropolis_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/rao_blackwell_mh_slang_oracle/main_shaders/chain.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/rao_blackwell_mh_slang_oracle/main_shaders/path.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/metropolis.slang")
    # Test-only kernel running the slice-sampling-luminaire template's proposals at fixed receivers.
    set(slice_sampling_luminaire_shaders
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/slice_sampling_luminaire_slang_oracle/main_shaders")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME slice_sampling_luminaire_estimators
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/slice_sampling_luminaire_estimators.slang" COMPUTE SliceSamplingEstimatorsMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders" "${slice_sampling_luminaire_shaders}"
        DEPENDS "${slice_sampling_luminaire_shaders}/slice_sampling.slang" "${slice_sampling_luminaire_shaders}/luminaire.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/slice_sampling_luminaire_estimators_layout.h"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/math.slang")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME wave_tracing_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_tracing_parity.slang" COMPUTE WaveTracingParityMain
        INCLUDES "${renderer_shader_directory}" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture/main_shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_tracing_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture/main_shaders/wave.slang"
                "${renderer_shader_directory}/spectral_sensor.slang" "${renderer_shader_directory}/spectral_sensor_layout.h")
    # The scalar, cone and spectrum cases compile without the scene queries.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME wave_scalar_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_tracing_parity.slang" COMPUTE WaveScalarParityMain
        INCLUDES "${renderer_shader_directory}" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture/main_shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_tracing_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture/main_shaders/wave.slang"
                "${renderer_shader_directory}/spectral_sensor.slang" "${renderer_shader_directory}/spectral_sensor_layout.h")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME wave_fft_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_tracing_parity.slang" COMPUTE WaveFftParityMain
        INCLUDES "${renderer_shader_directory}" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture/main_shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_fft_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_tracing_parity_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_scene_query_fixture.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture/main_shaders/wave.slang"
                "${renderer_shader_directory}/wave_connection.slang")
    # Test-only kernel running the steinberg-physical-optics template's scattering core against its CPU oracle.
    set(steinberg_physical_optics_shaders
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/steinberg_physical_optics_slang_oracle/main_shaders")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME steinberg_physical_optics_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/steinberg_physical_optics_parity.slang" COMPUTE PhysicalOpticsParityMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders" "${steinberg_physical_optics_shaders}"
                 "${renderer_shader_directory}"
        DEPENDS "${steinberg_physical_optics_shaders}/wave_optics.slang" "${renderer_shader_directory}/spectral_sensor.slang"
                "${renderer_shader_directory}/wave_polarization.slang"
                "${renderer_shader_directory}/spectral_sensor_layout.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/steinberg_physical_optics_parity_layout.h"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/math.slang")
    # Test-only kernel running wave_polarization.slang's volume phase matrices against the CPU twin.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME wave_polarization_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_polarization_parity.slang" COMPUTE WavePolarizationParityMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders" "${renderer_shader_directory}"
        DEPENDS "${renderer_shader_directory}/wave_polarization.slang"
                "${renderer_shader_directory}/wave_polarization_layout.h"
                "${renderer_shader_directory}/wave_field.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_polarization_parity_layout.h"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/math.slang")
    set(guided_fg_oracle_shaders
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/guided_restir_fg_plus_slang_oracle/main_shaders")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME guided_fg_parity
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/guided_fg_parity.slang" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders"
                 "${guided_fg_oracle_shaders}"
        DEPENDS "${guided_fg_oracle_shaders}/core.slang"
                "${guided_fg_oracle_shaders}/projection.slang")
    set(restir_di_oracle_shaders
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/restir_di_slang_oracle/main_shaders")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME restir_selection
        SOURCE "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/tests/restir_selection.slang" COMPUTE ComputeMain
        INCLUDES ${renderer_shader_includes}
                 "${restir_di_oracle_shaders}"
        DEPENDS "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/prepared_categorical.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/include/ludus/foundation/math/detail/prepared_categorical_layout.h"
                "${restir_di_oracle_shaders}/initial_emitter_sampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/graphics/renderer/scene_shader_layout.h")
    target_sources(ludus_renderer_render_tests PRIVATE tests/anisotropic_ggx_gpu_tests.cpp)
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME anisotropic_ggx_probe
        SOURCE tests/anisotropic_ggx_probe.slang COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format"
                 "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders"
        DEPENDS shaders/material_scattering.slang)
    target_sources(ludus_renderer_render_tests PRIVATE tests/fog_trial.cpp)
    set_source_files_properties(tests/fog_trial.cpp PROPERTIES COMPILE_DEFINITIONS
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    foreach(stage Build Resolve)
        ludus_compile_shader(TARGET ludus_renderer_render_tests NAME "fog_trial_${stage}"
            SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/fog_trial.lusl" COMPUTE "${stage}Main"
            INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                     "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders")
    endforeach()
    # Issue #3139: the frames that sampling and evaluation recover, against analytic cylinder frames.
    target_sources(ludus_renderer_render_tests PRIVATE tests/anisotropic_frame_gpu_tests.cpp)
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME anisotropic_frame_probe
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/anisotropic_frame_probe.lusl" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/content/scene_format/include/ludus/content/scene_format"
                 "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/material_scattering.slang")
    target_sources(ludus_renderer_render_tests PRIVATE tests/wave_polarization_sweep_gpu_tests.cpp)
    # Issue #2954: the engine's polarimetric helpers on the frame-singularity sweep, against the CPU oracle.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME wave_polarization_sweep_gpu
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_polarization_sweep_gpu.slang" COMPUTE WavePolarizationSweepMain
        INCLUDES "${renderer_shader_directory}" "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders"
                 "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${renderer_shader_directory}/wave_polarization.slang" "${renderer_shader_directory}/wave_field.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wave_polarization_sweep_layout.h")
    target_sources(ludus_renderer_render_tests PRIVATE tests/orthonormal_basis_gpu_tests.cpp)
    # FoundationMath's shader orthonormal basis, which the ReSTIR GI template samples hemispheres with.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME orthonormal_basis_gpu
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/orthonormal_basis_gpu.slang" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/orthonormal_basis.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/orthonormal_basis_gpu_layout.h")
    target_sources(ludus_renderer_render_tests PRIVATE tests/aperture_gpu_tests.cpp)
    # FoundationMath's shader aperture mapping, which the reference path tracer's thin lens samples.
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME aperture_gpu
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/aperture_gpu.slang" COMPUTE ComputeMain
        INCLUDES "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
        DEPENDS "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/aperture.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/aperture_gpu_layout.h")
    ludus_compile_shader(TARGET ludus_renderer_render_tests NAME pairwise_reuse
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/pairwise_reuse.slang" COMPUTE ComputeMain
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                 "${restir_di_oracle_shaders}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/graphics/renderer"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/stochastic_reuse.slang"
                "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders/stochastic_pairwise_mis.slang"
                "${restir_di_oracle_shaders}/pairwise_weights.slang"
                "${restir_di_oracle_shaders}/pairwise_distribution.slang")
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_gpu_preview renderer_gpu_preview_software renderer_gpu_preview_visibility_full renderer_gpu_preview_hit_cached renderer_gpu_preview_group32 renderer_gpu_preview_group64 renderer_gpu_preview_group128 renderer_gpu_preview_group8x8)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_gpu_preview_image)
    # The GPU preview tests draw the image pass with renderer_gpu_preview_image.lusl and its Slang original.
    ludus_compile_renderer_slang_baselines(ludus_renderer_render_tests renderer_gpu_preview_image)
    # Manual timing tool for reference captures on a cooked scene; not a CTest case.
    add_executable(ludus_reference_benchmark tests/reference_benchmark.cpp)
    target_link_libraries(ludus_reference_benchmark PRIVATE
        Ludus::GraphicsRenderer Ludus::Resources Ludus::Content Ludus::FoundationContainers Ludus::FoundationFilesystem
        Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_reference_benchmark)
    ludus_compile_renderer_shaders(TARGET ludus_reference_benchmark SHADERS
        renderer_flat renderer_composite renderer_authored renderer_authored_shadow renderer_shadow renderer_output
        renderer_reference renderer_reference_optical renderer_reference_reduce renderer_reference_repeat_closest
        renderer_reference_repeat_visibility renderer_reference_permuted)
    # The slang kernel times the LUSL reference recipes' Slang original in the same process.
    ludus_compile_renderer_slang_baselines(ludus_reference_benchmark renderer_reference renderer_reference_optical)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_reference renderer_reference_optical
        renderer_reference_reduce renderer_reference_repeat_closest renderer_reference_repeat_visibility
        renderer_reference_permuted)
    # The reference parity cases draw every raw-AOV scene with the LUSL kernels and their Slang original.
    ludus_compile_renderer_slang_baselines(ludus_renderer_render_tests renderer_reference renderer_reference_optical
        renderer_reference_reduce renderer_reference_repeat_closest renderer_reference_repeat_visibility
        renderer_reference_permuted)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_flat)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_composite)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_overlay)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_selection_mask renderer_selection_outline)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_grid)
    # The skin parity test reads the LUSL recipes' reflection and slot tables beside their Slang originals.
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_skin_blur renderer_skin_composite)
    # The atmosphere parity test reads the LUSL display recipe's reflection and slot table beside its Slang original.
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_atmosphere_display)
    ludus_compile_renderer_slang_baselines(ludus_renderer_render_tests
        renderer_overlay renderer_grid renderer_selection_mask renderer_selection_outline
        renderer_skin_blur renderer_skin_composite renderer_material renderer_flat renderer_output renderer_shadow
        renderer_atmosphere_transmittance renderer_atmosphere_multiple renderer_atmosphere_sky
        renderer_atmosphere_display renderer_atmosphere_cloud_shadow renderer_atmosphere_deferred renderer_skin_deferred
        renderer_atmosphere_skin_deferred)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_material)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_clustered)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_clustered_shadow)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_lit)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_lit_shadow)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_shadow)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_output)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS
        renderer_surface renderer_surface_shadow renderer_clustered_surface renderer_clustered_surface_shadow)
    # The lit parity test draws every configuration of renderer_lit.lusl beside its Slang original (LUSL L5d wave 2).
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS
        renderer_lit_debug renderer_lit_debug_shadow renderer_clustered_authored_debug
        renderer_clustered_authored_debug_shadow)
    ludus_compile_renderer_slang_baselines(ludus_renderer_render_tests
        renderer_lit renderer_lit_shadow renderer_clustered renderer_clustered_shadow renderer_surface
        renderer_surface_shadow renderer_clustered_surface renderer_clustered_surface_shadow renderer_authored
        renderer_authored_shadow renderer_clustered_authored renderer_clustered_authored_shadow
        renderer_lit_debug renderer_lit_debug_shadow
        renderer_clustered_authored_debug renderer_clustered_authored_debug_shadow)
    ludus_cook_texture(TARGET ludus_renderer_render_tests NAME l4_bake SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/l4-bake.texture.json")
    ludus_cook_texture(TARGET ludus_renderer_render_tests NAME l3_color
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/l3-color.texture.json")
    # Keep transport/math parity in named cases: the polygon kernel alone needed 169 s
    # to compile and execute on the CI software Vulkan adapter. A shared 60 s deadline
    # hid which kernel stalled and could never qualify the complete pixel suite.
    # The render-graph frame cases run as their own test: together with the direct renderer
    # cases they reached 181.9 s of the 180 s sanitizer deadline (batch 44615321098, ASan 4/4).
    # The skin LUSL/Slang parity case draws 13 skin scenes, about 5 s each under ASan on lavapipe. The render-graph
    # frame cases timed out inside it after 108 s and 119 s of other cases (batches 46429621684 and 46724598024, after
    # more than 72 s and 61 s in it), so it runs as its own test.
    # The deferred shadow parity case draws its ten sections' scenes from the LUSL and the Slang-original default graph.
    # It took 59 s of ludus_renderer_pixels' 120 s on a slow hosted Mac whose other GPU suites also ran 1.3-1.9 times
    # their usual time, and the group timed out there after 86 s in the batch before (batches 48503043844 and
    # 48402807006), so it runs as its own test, as it does in the DXIL suite.
    set(renderer_pixel_exclusions
        "~[reference-compute]~[polygon-sampling]~[metropolis]~[steinberg-physical-optics]~[skin-parity]~[depth-separation]~[deferred-shadow-parity]~[terrain-layers]")
    add_test(NAME ludus_renderer_pixels COMMAND ludus_renderer_render_tests
        "${renderer_pixel_exclusions}~[render-graph]" --durations yes)
    # The cloud-layer frame cases took about 55 s of the render-graph group on hosted macOS, which used 118.4 s and then
    # timed out at its 120 s deadline (batches 50878360374 and 50939666369), so they run as their own test.
    # The rest then took 219-268 s of its 300 s deadline under the Linux sanitizers (batches 50995707165 and
    # 50939666369), so the atmosphere and clustered deferred cases, with the largest shaders, are separate as well.
    add_test(NAME ludus_renderer_graph_pixels COMMAND ludus_renderer_render_tests
        "[render-graph]${renderer_pixel_exclusions}~[cloud-layer]~[atmosphere]~[clustered-deferred]" --durations yes)
    add_test(NAME ludus_renderer_atmosphere_pixels COMMAND ludus_renderer_render_tests
        "[render-graph][atmosphere]${renderer_pixel_exclusions}~[cloud-layer]" --durations yes)
    add_test(NAME ludus_renderer_clustered_deferred_pixels COMMAND ludus_renderer_render_tests
        "[render-graph][clustered-deferred]${renderer_pixel_exclusions}~[cloud-layer]~[atmosphere]" --durations yes)
    add_test(NAME ludus_renderer_cloud_layer_pixels COMMAND ludus_renderer_render_tests
        "[render-graph][cloud-layer]${renderer_pixel_exclusions}" --durations yes)
    catch_discover_tests(ludus_renderer_render_tests TEST_SPEC "[depth-separation]"
        TEST_PREFIX "ludus_renderer_depth_separation: "
        PROPERTIES LABELS "renderer;gpu" TIMEOUT ${renderer_test_case_timeout_seconds}
        SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)

    # Raw-AOV parity alone performs three separately compiled captures (83 s on idle lavapipe).
    # Thanks to Catch2's authors, "CMake integration", automatic test registration:
    # https://github.com/catchorg/Catch2/blob/v3.4.0/docs/cmake-integration.md
    # Discover reference and wave transport/math cases so none shares a frame-test deadline.
    catch_discover_tests(ludus_renderer_render_tests TEST_SPEC "[reference-compute]"
        TEST_PREFIX "ludus_renderer_reference: " TEST_LIST LUDUS_RENDERER_REFERENCE_CASES
        EXTRA_ARGS --durations yes PROPERTIES TIMEOUT ${renderer_test_case_timeout_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
    set(renderer_reference_labels "renderer;gpu")
    if(APPLE)
        list(APPEND renderer_reference_labels macos)
    endif()
    # Catch2 3.4 flattens list-valued PROPERTIES. Apply labels after runtime discovery
    # instead, retaining every label and the scalar timeout/skip properties.
    set(renderer_reference_labels_file "${CMAKE_CURRENT_BINARY_DIR}/renderer_reference_labels.cmake")
    file(WRITE "${renderer_reference_labels_file}"
        "if(LUDUS_RENDERER_REFERENCE_CASES)\n"
        "    set_tests_properties(\${LUDUS_RENDERER_REFERENCE_CASES} PROPERTIES LABELS \"${renderer_reference_labels}\")\n"
        "endif()\n")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN))
        # Batch 46059477757 reached 600 s with two cold optical captures in this case. Keep the bitwise
        # Slang comparison on the same device and allow one further cold preparation budget for the case.
        math(EXPR renderer_utd_case_timeout_seconds
            "${renderer_test_case_timeout_seconds} + ${renderer_test_reference_cold_gpu_timeout_seconds}")
        set(renderer_utd_test "ludus_renderer_reference: GPU-compute raw AOVs match the CPU oracle: UTD edge diffraction scene connections")
        # CTest reads this file without the project's CMake policies, including CMP0057 for IN_LIST.
        file(APPEND "${renderer_reference_labels_file}"
            "list(FIND LUDUS_RENDERER_REFERENCE_CASES \"${renderer_utd_test}\" renderer_utd_test_index)\n"
            "if(NOT renderer_utd_test_index EQUAL -1)\n"
            "    set_tests_properties(\"${renderer_utd_test}\" PROPERTIES TIMEOUT ${renderer_utd_case_timeout_seconds})\n"
            "endif()\n")
        # The elliptical cone extrema took 390 s and 459 s, then exceeded 600 s, under ASan on lavapipe (batches
        # 46349958975, 46340216577, 46429621684). Give it the same further cold preparation budget. So does the wave
        # region traversal, whose four scenes took 549.5 s and then exceeded 600 s (the #2678 and #2696 sanitizer
        # evidence). The distant wave connections' four scenes exceeded even 900 s together (batch 47590499428), so
        # each scene is now its own case under the ordinary deadline.
        foreach(renderer_slow_test
                "ludus_renderer_reference: Elliptical cone GPU extrema match the independent float64 oracle"
                "ludus_renderer_reference: Wave region GPU traversal matches the CPU scene BVH")
            file(APPEND "${renderer_reference_labels_file}"
                "list(FIND LUDUS_RENDERER_REFERENCE_CASES \"${renderer_slow_test}\" renderer_slow_test_index)\n"
                "if(NOT renderer_slow_test_index EQUAL -1)\n"
                "    set_tests_properties(\"${renderer_slow_test}\" PROPERTIES TIMEOUT ${renderer_utd_case_timeout_seconds})\n"
                "endif()\n")
        endforeach()
    endif()
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${renderer_reference_labels_file}")
    add_test(NAME ludus_renderer_polygon_sampling_parity COMMAND ludus_renderer_render_tests
        "[polygon-sampling]" --durations yes)
    add_test(NAME ludus_renderer_metropolis_parity COMMAND ludus_renderer_render_tests
        "[metropolis]" --durations yes)
    add_test(NAME ludus_renderer_physical_optics_parity COMMAND ludus_renderer_render_tests
        "[steinberg-physical-optics]" --durations yes)
    add_test(NAME ludus_renderer_skin_parity COMMAND ludus_renderer_render_tests "[skin-parity]" --durations yes)
    add_test(NAME ludus_renderer_deferred_shadow_parity COMMAND ludus_renderer_render_tests "[deferred-shadow-parity]"
        --durations yes)
    # Layered terrain compares every pixel of about 150 images with a CPU oracle, outside the shared raster deadline.
    add_test(NAME ludus_renderer_terrain_layer_pixels COMMAND ludus_renderer_render_tests "[terrain-layers]"
        --durations yes)
    set_tests_properties(ludus_renderer_pixels ludus_renderer_graph_pixels ludus_renderer_cloud_layer_pixels
        ludus_renderer_atmosphere_pixels ludus_renderer_clustered_deferred_pixels
        ludus_renderer_skin_parity ludus_renderer_deferred_shadow_parity ludus_renderer_terrain_layer_pixels
        PROPERTIES LABELS "renderer;gpu" TIMEOUT ${renderer_test_raster_timeout_seconds})
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN))
        # Batch 47478164690 reached 180 s in this group after passing the atmosphere parity and several skin cases.
        # Give the combined cold lavapipe graph cases their own bounded deadline under sanitizers.
        # Skin parity passed in 179.2 s and then exceeded 180 s (batches 52566244722 and 52673266554);
        # the renderer pixels took 160.7 s in the first.
        set_property(TEST ludus_renderer_pixels ludus_renderer_skin_parity ludus_renderer_graph_pixels
            ludus_renderer_cloud_layer_pixels ludus_renderer_atmosphere_pixels
            ludus_renderer_clustered_deferred_pixels PROPERTY TIMEOUT 300)
    endif()
    set_tests_properties(ludus_renderer_physical_optics_parity
        PROPERTIES LABELS "renderer;gpu" TIMEOUT 60)
    set_tests_properties(ludus_renderer_polygon_sampling_parity
        PROPERTIES LABELS "renderer;gpu" TIMEOUT 300)
    set_tests_properties(ludus_renderer_metropolis_parity
        PROPERTIES LABELS "renderer;gpu" TIMEOUT ${renderer_test_case_timeout_seconds})
    if(APPLE)
        set_property(TEST ludus_renderer_pixels ludus_renderer_graph_pixels ludus_renderer_cloud_layer_pixels
            ludus_renderer_atmosphere_pixels ludus_renderer_clustered_deferred_pixels
            ludus_renderer_skin_parity ludus_renderer_deferred_shadow_parity ludus_renderer_polygon_sampling_parity ludus_renderer_metropolis_parity
            ludus_renderer_physical_optics_parity ludus_renderer_terrain_layer_pixels
            APPEND PROPERTY LABELS macos)
    endif()
endif()

if(TARGET ludus_renderer_render_tests AND LUDUS_SPIRV_CROSS)
    target_compile_definitions(ludus_renderer_render_tests PRIVATE LUDUS_TEST_RAY=1)
    ludus_compile_ray_queries(TARGET ludus_renderer_render_tests NAME ray_query)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/dynamic_ray" dynamic-ray)
    add_executable(ludus_dynamic_bvh tests/dynamic_bvh.cpp)
    target_link_libraries(ludus_dynamic_bvh PRIVATE ludus_dynamic_ray_replay)
    ludus_apply_project_defaults(ludus_dynamic_bvh)
    add_test(NAME ludus_dynamic_bvh COMMAND ludus_dynamic_bvh)
    set_tests_properties(ludus_dynamic_bvh PROPERTIES LABELS "renderer;ray" TIMEOUT 60)
endif()

if(TARGET ludus_renderer_render_tests)
    ludus_compile_renderer_shaders(TARGET ludus_renderer_render_tests SHADERS renderer_authored renderer_authored_shadow renderer_clustered_authored renderer_clustered_authored_shadow
        renderer_clustered_clear_coat_trial)
endif()

# The portable RG2/RG3 pixel suites (tests/render_graph_render_tests.cpp and the RG4 pool suite)
# draw cooked fixture graphs. Cook each fixture for the target's native profile, as RG2_TEST_PROFILES
# in the calling scope names it, and publish the runtime package directories the suites load.
function(ludus_add_render_graph_pixel_fixtures target)
    # bound: per-draw uniform values; bound_lusl: the same graph with LUSL callbacks;
    # masked_color/masked_depth: authored masked coverage parity; merge/merge_split: the RG4b pass-merging pair
    # (opaque clear, transparent load, final depth Discard) and its control with a bilinear read in between.
    foreach(kind surface offscreen depth bound bound_lusl bound_lusl_variant masked_color masked_depth independent merge merge_split)
        set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${kind}")
        if(kind STREQUAL "bound_lusl_variant")
            ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/bound_lusl"
                "${staged}" color.lusl)
            configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/bound_color_variant.lusl"
                "${staged}/main_shaders/color.lusl" COPYONLY)
        else()
            ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/${kind}" "${staged}")
        endif()
        if(kind STREQUAL "merge" OR kind STREQUAL "merge_split")
            # The RG4b merging pair shares the offscreen fixture's shaders, as the transparent fixture does.
            ludus_stage_render_graph_inputs("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/offscreen/main_shaders"
                "${staged}/main_shaders")
        endif()
        if(kind STREQUAL "masked_color" OR kind STREQUAL "masked_depth")
            configure_file("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/masked_coverage.slang"
                "${staged}/main_shaders/coverage.slang" COPYONLY)
        endif()
        ludus_compile_render_graph(TARGET ${target} NAME rg2_${kind}
            MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_${kind}_RUNTIME_PACKAGE PARENT_PATH directory)
        string(TOUPPER "${kind}" constant)
        target_compile_definitions(${target} PRIVATE LUDUS_RG3_${constant}_DIRECTORY="${directory}")
        set(rg2_${kind}_RUNTIME_PACKAGE "${rg2_${kind}_RUNTIME_PACKAGE}" PARENT_SCOPE)
    endforeach()
    # The Slang original of the composite; the suite compares its pixels with the LUSL renderer_composite recipe.
    ludus_compile_renderer_slang_baselines(${target} renderer_composite)
    # A game's stages over one shared helper, from LUSL and from Slang; the composite recipe case draws both.
    foreach(language lusl slang)
        ludus_compile_shader(TARGET ${target} NAME shared_${language} RASTER
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/composite_recipe/shared_stages.${language}"
            VERTEX VertexMain FRAGMENT FragmentMain
            INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders")
    endforeach()
    ludus_compile_shader(TARGET ${target} NAME rg2_depth_display RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/depth_display.slang" VERTEX VSMain FRAGMENT PSMain)
    ludus_compile_shader(TARGET ${target} NAME rg2_depth_bits RASTER
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/depth_bits.slang" VERTEX VSMain FRAGMENT PSMain)
    target_include_directories(${target} PRIVATE ../rhi/src "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_link_libraries(${target} PRIVATE Ludus::FoundationFilesystem)
endfunction()

# Issue 2222: two ordered scene compute passes share a 9,232-byte native record, which Direct3D 12 holds in
# byte-address storage. Cook it for the profiles RG2_TEST_PROFILES names in the calling scope.
function(ludus_add_native_edge_table_fixture target)
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${target}/native_edge_table")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/native_edge_table" "${staged}")
    ludus_compile_render_graph(TARGET ${target} NAME rg2_native_edge_table
        MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_native_edge_table_RUNTIME_PACKAGE PARENT_PATH directory)
    target_compile_definitions(${target} PRIVATE LUDUS_RG3_NATIVE_EDGE_TABLE_DIRECTORY="${directory}")
endfunction()

# Edge parity (issues 3941, 3942 and 3960): cook the edge_hit or edge_visibility fixture once per named configuration for
# the profiles RG2_TEST_PROFILES names in the calling scope, or the ray suite's own. Each configuration's runtime
# package directory reaches the sources as LUDUS_RG3_<FIXTURE>_<CONFIGURATION>_DIRECTORY, and its path joins the target's
# LUDUS_EDGE_PARITY_PACKAGES property.
function(ludus_add_edge_parity_fixture target fixture)
    set(source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/${fixture}")
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${target}/${fixture}")
    ludus_stage_render_graph_fixture("${source}" "${staged}")
    string(TOUPPER "${fixture}" fixture_definition)
    foreach(configuration IN LISTS ARGN)
        string(TOLOWER "${configuration}" configuration_suffix)
        string(TOUPPER "${configuration}" configuration_definition)
        set(name rg2_${fixture}_${configuration_suffix})
        ludus_compile_render_graph(TARGET ${target} NAME ${name}
            MANIFEST "${staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET ${name}_RUNTIME_PACKAGE PARENT_PATH directory)
        target_compile_definitions(${target} PRIVATE
            "LUDUS_RG3_${fixture_definition}_${configuration_definition}_DIRECTORY=\"${directory}\"")
        set_property(TARGET ${target} APPEND PROPERTY LUDUS_EDGE_PARITY_PACKAGES "${${name}_RUNTIME_PACKAGE}")
    endforeach()
    target_include_directories(${target} PRIVATE "${source}/main_shaders")
endfunction()

# Single-slit visibility fix and UTD edge-leg parity (issue 3943): generate fixed_named.lusl by applying the actual
# luslc language-server LUSL0561 quick fix to raw_named.lusl, verify it matches handwritten_named.lusl byte for byte,
# and cook the graph once per named configuration.
function(ludus_add_single_slit_visibility_fixture target)
    set(source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/single_slit_visibility")
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${target}/single_slit_visibility")
    ludus_stage_render_graph_fixture("${source}" "${staged}")
    set(fixed_source "${staged}/main_shaders/fixed_named.lusl")
    set(fix_report "${staged}/visibility_fix_report.json")
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    _ludus_resolve_luslc(single_slit_luslc single_slit_luslc_depends "${source}/main_shaders/raw_named.lusl")
    add_custom_command(
        OUTPUT "${fixed_source}" "${fix_report}"
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/python/apply_visibility_fix.py"
                --luslc "${single_slit_luslc}"
                --sdk-shaders "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
                --math-shaders "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
                --include "${source}/main_shaders/single_slit_cases.luslh"
                --include "${source}/main_shaders/direct_record.luslh"
                --resources-header "${source}/fix_resources.luslh"
                --input "${source}/main_shaders/raw_named.lusl"
                --output "${fixed_source}"
                --compare-handwritten "${source}/main_shaders/handwritten_named.lusl"
                --json-report "${fix_report}"
        DEPENDS "${PROJECT_SOURCE_DIR}/scripts/python/apply_visibility_fix.py"
                "${source}/main_shaders/raw_named.lusl"
                "${source}/main_shaders/handwritten_named.lusl"
                "${source}/main_shaders/single_slit_cases.luslh"
                "${source}/main_shaders/direct_record.luslh"
                "${source}/fix_resources.luslh"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_shader.luslh"
                ${single_slit_luslc_depends}
        COMMENT "Applying LUSL0561 quick fix to single-slit visibility shader"
        VERBATIM)
    set(fix_target "${target}_single_slit_fix")
    add_custom_target("${fix_target}" DEPENDS "${fixed_source}" "${fix_report}")
    foreach(configuration IN LISTS ARGN)
        string(TOLOWER "${configuration}" configuration_suffix)
        string(TOUPPER "${configuration}" configuration_definition)
        set(name rg2_single_slit_visibility_${configuration_suffix})
        ludus_compile_render_graph(TARGET ${target} NAME ${name}
            MANIFEST "${staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        add_dependencies("${target}" "${fix_target}")
        if(TARGET "${name}_build")
            add_dependencies("${name}_build" "${fix_target}")
        endif()
        cmake_path(GET ${name}_RUNTIME_PACKAGE PARENT_PATH directory)
        target_compile_definitions(${target} PRIVATE
            "LUDUS_RG3_SINGLE_SLIT_VISIBILITY_${configuration_definition}_DIRECTORY=\"${directory}\"")
    endforeach()
    target_include_directories(${target} PRIVATE "${source}/main_shaders")
endfunction()

# Disable every ToneMap and Antialias node of a staged root graph, so the graph exports clamped linear colour.
include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/renderer/linear_graph.cmake")

# The default graph ends in a ToneMap that only a clustered deferred resolve can apply. The parity tests compare
# linear radiance, so their copies of the default graph disable it, which exports clamped linear colour.
function(ludus_stage_linear_default_render_graph staged)
    foreach(file IN LISTS default_render_graph_files)
        configure_file("${default_render_graph}/${file}" "${staged}/${file}" COPYONLY)
    endforeach()
    ludus_disable_staged_tone_maps("${staged}")
endfunction()

# The default-graph pixel suites (tests/render_graph_default_render_tests.cpp and its atmosphere half,
# tests/render_graph_atmosphere_render_tests.cpp) draw the forward-lit
# template, a clustered-forward control and the clustered deferred default graph with and without
# its depth prepass. Cook the template for the profile RG2_TEST_PROFILES names in the calling scope;
# the default-graph copies keep the host family's configured profiles. Publish the runtime package
# directories the suite loads.
function(ludus_add_default_render_graph_fixtures target)
    set(forward_source "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/forward_lit")
    set(forward_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/forward_lit")
    foreach(file main.lurender.json rasterize.lurender.json main_shaders/geometry.lusl main_shaders/color.lusl)
        configure_file("${forward_source}/${file}" "${forward_staged}/${file}" COPYONLY)
    endforeach()
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "${RG2_TEST_PROFILES}")
    configure_file("${forward_source}/main.lushader.json.in" "${forward_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ${target} NAME rg2_forward_lit
        MANIFEST "${forward_staged}/main.lushader.json" RUNTIME_PACKAGE)
    # A cooked clustered-forward control shares the exact default material and geometry callbacks.
    set(clustered_forward_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/clustered_forward")
    ludus_stage_linear_default_render_graph("${clustered_forward_staged}")
    # The clustered-forward profile has no baked-lighting consumer, so the control leaves Baked Lighting
    # unconnected in every configuration and its optional subgraph input renders in realtime.
    file(READ "${clustered_forward_staged}/main.lurender.json" clustered_forward_graph)
    string(JSON clustered_forward_configurations LENGTH "${clustered_forward_graph}" configurations)
    math(EXPR clustered_forward_last "${clustered_forward_configurations} - 1")
    foreach(configuration RANGE ${clustered_forward_last})
        string(JSON clustered_forward_edges LENGTH "${clustered_forward_graph}" configurations ${configuration} edges)
        math(EXPR clustered_forward_edge "${clustered_forward_edges} - 1")
        while(clustered_forward_edge GREATER_EQUAL 0)
            string(JSON clustered_forward_from GET "${clustered_forward_graph}"
                configurations ${configuration} edges ${clustered_forward_edge} from)
            if(clustered_forward_from STREQUAL "scene.bakedLighting")
                string(JSON clustered_forward_graph REMOVE "${clustered_forward_graph}"
                    configurations ${configuration} edges ${clustered_forward_edge})
            endif()
            math(EXPR clustered_forward_edge "${clustered_forward_edge} - 1")
        endwhile()
    endforeach()
    file(WRITE "${clustered_forward_staged}/main.lurender.json" "${clustered_forward_graph}\n")
    file(READ "${default_render_graph}/main.lushader.json" clustered_forward_manifest)
    string(JSON clustered_forward_manifest SET "${clustered_forward_manifest}" techniques 0 scene_interface profile "\"ClusteredForward\"")
    string(JSON clustered_forward_manifest SET "${clustered_forward_manifest}" programs 1 function "\"ForwardMain\"")
    string(JSON clustered_forward_manifest REMOVE "${clustered_forward_manifest}" programs 3)
    file(WRITE "${clustered_forward_staged}/main.lushader.json" "${clustered_forward_manifest}\n")
    ludus_compile_render_graph(TARGET ${target} NAME rg2_clustered_forward_control
        MANIFEST "${clustered_forward_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_clustered_forward_control_RUNTIME_PACKAGE PARENT_PATH clustered_forward_package_directory)
    target_compile_definitions(${target} PRIVATE
        LUDUS_RG3_CLUSTERED_FORWARD_DIRECTORY="${clustered_forward_package_directory}")
    set(clustered_deferred_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/clustered_deferred")
    ludus_stage_linear_default_render_graph("${clustered_deferred_staged}")
    foreach(configuration Default ZPrepass)
        ludus_compile_render_graph(TARGET ${target} NAME rg2_clustered_${configuration}
            MANIFEST "${clustered_deferred_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_clustered_${configuration}_RUNTIME_PACKAGE PARENT_PATH clustered_package_directory)
        string(TOUPPER "${configuration}" configuration_constant)
        target_compile_definitions(${target} PRIVATE
            LUDUS_RG3_CLUSTERED_${configuration_constant}_DIRECTORY="${clustered_package_directory}")
    endforeach()
    set(edited_lighting_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/edited_lighting")
    ludus_stage_linear_default_render_graph("${edited_lighting_staged}")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/edited_lighting.lusl"
        "${edited_lighting_staged}/main_shaders/lighting.lusl" COPYONLY)
    ludus_compile_render_graph(TARGET ${target} NAME rg2_edited_lighting
        MANIFEST "${edited_lighting_staged}/main.lushader.json" CONFIGURATION Default RUNTIME_PACKAGE)
    cmake_path(GET rg2_edited_lighting_RUNTIME_PACKAGE PARENT_PATH edited_lighting_directory)
    target_compile_definitions(${target} PRIVATE LUDUS_RG3_EDITED_LIGHTING_DIRECTORY="${edited_lighting_directory}")
    # LUSL L5d wave 2: the same default graph cooked from the retained Slang originals of its lit and deferred
    # recipes (renderer_clustered_authored.slang, renderer_deferred_material.slang, renderer_deferred_lighting.slang),
    # which the deferred parity case draws beside the LUSL recipes on one device.
    ludus_get_renderer_shader_roots(renderer_directory renderer_includes)
    file(READ "${renderer_directory}/recipes.json" baseline_recipes)
    foreach(recipe renderer_authored renderer_authored_shadow renderer_clustered_authored renderer_clustered_authored_shadow
            renderer_clustered_authored_depth renderer_deferred_material renderer_deferred_lighting)
        string(REGEX REPLACE "_(shadow|depth)$" "" original "${recipe}")
        string(JSON baseline_recipes SET "${baseline_recipes}" "${recipe}" source "\"${original}.slang\"")
        string(JSON baseline_recipes REMOVE "${baseline_recipes}" "${recipe}" defines)
    endforeach()
    set(baseline_manifest "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/clustered_slang_recipes.json")
    file(CONFIGURE OUTPUT "${baseline_manifest}" CONTENT "${baseline_recipes}\n" @ONLY)
    set(clustered_slang_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/clustered_slang_oracle")
    ludus_stage_render_graph_fixture(
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/default_slang_oracle"
        "${clustered_slang_staged}")
    ludus_disable_staged_tone_maps("${clustered_slang_staged}")
    set(_LUDUS_RENDER_GRAPH_RECIPE_MANIFEST "${baseline_manifest}")
    ludus_compile_render_graph(TARGET ${target} NAME rg2_clustered_slang
        MANIFEST "${clustered_slang_staged}/main.lushader.json" CONFIGURATION Default RUNTIME_PACKAGE)
    if(target STREQUAL "ludus_renderer_render_tests" AND renderer_capture_fixture_target AND
       TARGET "${renderer_capture_fixture_target}")
        # Reuse this fixture's owned retained-Slang recipe manifest for the G3 matched pair too.
        foreach(configuration Default ZPrepass)
            ludus_compile_render_graph(TARGET ${renderer_capture_fixture_target} NAME capture_slang_${configuration}
                MANIFEST "${capture_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
            cmake_path(GET capture_slang_${configuration}_RUNTIME_PACKAGE PARENT_PATH capture_slang_directory)
            string(TOUPPER "${configuration}" configuration_constant)
            target_compile_definitions(${renderer_capture_fixture_target} PRIVATE
                LUDUS_CAPTURE_SLANG_${configuration_constant}_DIRECTORY="${capture_slang_directory}")
        endforeach()
    endif()
    unset(_LUDUS_RENDER_GRAPH_RECIPE_MANIFEST)
    cmake_path(GET rg2_clustered_slang_RUNTIME_PACKAGE PARENT_PATH clustered_slang_package_directory)
    target_compile_definitions(${target} PRIVATE
        LUDUS_RG3_CLUSTERED_SLANG_DIRECTORY="${clustered_slang_package_directory}")
    cmake_path(GET rg2_forward_lit_RUNTIME_PACKAGE PARENT_PATH forward_package_directory)
    target_compile_definitions(${target} PRIVATE LUDUS_RG3_FORWARD_DIRECTORY="${forward_package_directory}")
    target_link_libraries(${target} PRIVATE Ludus::FoundationFilesystem Ludus::ShaderDevelopment)
endfunction()

# G3: a small matched capture pair without building the complete reference renderer suite.
# The ordinary GPU test runs without an attached debugger. Explicit capture is opt-in.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(renderer_capture_fixture_target ludus_renderdoc_capture_tests)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(renderer_capture_fixture_target ludus_metal_pipeline_capture_tests)
endif()
if(TARGET ludus_rhi_render_tests AND renderer_capture_fixture_target)
    add_executable(${renderer_capture_fixture_target} tests/renderdoc_capture_tests.cpp)
    target_include_directories(${renderer_capture_fixture_target} PRIVATE ../rhi/src "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(${renderer_capture_fixture_target} PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem
        Ludus::FoundationThreading Ludus::FoundationTime ludus_test_files Catch2::Catch2WithMain)
    target_compile_definitions(${renderer_capture_fixture_target} PRIVATE
        LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds})
    ludus_apply_project_defaults(${renderer_capture_fixture_target})
    ludus_enable_test_exceptions(${renderer_capture_fixture_target})
    add_test(NAME ${renderer_capture_fixture_target} COMMAND ${renderer_capture_fixture_target})
    set_tests_properties(${renderer_capture_fixture_target} PROPERTIES
        LABELS "renderer;rhi;gpu" TIMEOUT ${renderer_test_case_timeout_seconds})
    ludus_add_software_vulkan_thread_stack(${renderer_capture_fixture_target})
    ludus_compile_renderer_shaders(TARGET ${renderer_capture_fixture_target} SHADERS renderer_composite)
    ludus_compile_shader(TARGET ${renderer_capture_fixture_target} NAME rg2_depth_display RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/depth_display.slang" VERTEX VSMain FRAGMENT PSMain)
    ludus_compile_shader(TARGET ${renderer_capture_fixture_target} NAME rg2_depth_bits RASTER
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/depth_bits.slang" VERTEX VSMain FRAGMENT PSMain)
    set(capture_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/renderdoc")
    ludus_stage_linear_default_render_graph("${capture_staged}")
    foreach(configuration Default ZPrepass)
        ludus_compile_render_graph(TARGET ${renderer_capture_fixture_target} NAME capture_${configuration}
            MANIFEST "${capture_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET capture_${configuration}_RUNTIME_PACKAGE PARENT_PATH capture_directory)
        string(TOUPPER "${configuration}" configuration_constant)
        target_compile_definitions(${renderer_capture_fixture_target} PRIVATE
            LUDUS_CAPTURE_${configuration_constant}_DIRECTORY="${capture_directory}")
    endforeach()
endif()

# Unchanged render graphs on the CPU render-graph executor and on the selected device, from one set of shader sources.
# Windows runs them on Direct3D 12, other hosts on their native backend. The CPU programs are a CTest fixture, because
# they need slangc, luslc and the host C++ compiler but nothing links them.
function(ludus_add_cpu_parity_tests)
    set(target ludus_render_graph_cpu_parity_tests)
    add_executable(ludus_render_graph_cpu_parity_tests tests/render_graph_cpu_raster_parity_tests.cpp
        tests/render_graph_cpu_detector_parity_tests.cpp tests/render_graph_cpu_history_parity_tests.cpp
        tests/render_graph_cpu_float64_parity_tests.cpp)
    target_link_libraries(${target} PRIVATE Ludus::GraphicsRenderer ludus_render_graph_cpu_kernel_library
        Ludus::FoundationFilesystem Ludus::FoundationHash Ludus::FoundationParsingJson Ludus::FoundationThreading
        Ludus::FoundationTime Catch2::Catch2WithMain)
    target_include_directories(${target} PRIVATE ../rhi/src "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_compile_definitions(${target} PRIVATE
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    ludus_apply_project_defaults(${target})
    ludus_enable_test_exceptions(${target})
    ludus_add_software_vulkan_thread_stack(${target})
    if(WIN32)
        ludus_configure_win32_target(${target})
        ludus_attach_d3d12_agility(${target} "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
        # Native float64 needs the packaged WARP, as in ludus_native_float64_tests. Its directory holds no other suite.
        set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cpu-parity/bin")
        ludus_attach_d3d12_warp(${target})
        # The cases also run on Linux and macOS, whose main threads get 8 MiB of stack (see the DXIL suites).
        target_link_options(${target} PRIVATE "LINKER:/STACK:8388608")
    endif()
    ludus_compile_renderer_shaders(TARGET ${target} SHADERS renderer_composite)
    ludus_compile_shader(TARGET ${target} NAME rg2_depth_display RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/depth_display.slang" VERTEX VSMain FRAGMENT PSMain)
    ludus_compile_shader(TARGET ${target} NAME rg2_depth_bits RASTER
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/depth_bits.slang" VERTEX VSMain FRAGMENT PSMain)

    set(templates "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs")
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/cpu_parity")
    ludus_stage_render_graph_fixture("${templates}/visibility_buffer" "${staged}/visibility_buffer")
    configure_file("${templates}/visibility_buffer/starter.lushader.json.in"
        "${staged}/visibility_buffer/starter.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ${target} NAME cpu_parity_visibility
        MANIFEST "${staged}/visibility_buffer/main.lushader.json" RUNTIME_PACKAGE)
    set(packages visibility)
    set(suites raster float64)
    if(NOT WIN32)
        # Direct3D 12 scene compute needs an ordered structured record and reads no visibility buffer, so its profile
        # rejects these unchanged graphs. Their host cases still run there.
        ludus_stage_render_graph_fixture("${templates}/virtual_detector" "${staged}/virtual_detector")
        ludus_stage_render_graph_fixture("${templates}/compute_ray_tracing" "${staged}/compute_ray_tracing")
        ludus_compile_render_graph(TARGET ${target} NAME cpu_parity_starter
            MANIFEST "${staged}/visibility_buffer/starter.lushader.json" RUNTIME_PACKAGE)
        ludus_compile_render_graph(TARGET ${target} NAME cpu_parity_detector
            MANIFEST "${staged}/virtual_detector/main.lushader.json" RUNTIME_PACKAGE)
        ludus_compile_render_graph(TARGET ${target} NAME cpu_parity_history
            MANIFEST "${staged}/compute_ray_tracing/main.lushader.json" CONFIGURATION ComputeBvh RUNTIME_PACKAGE)
        list(APPEND packages starter detector history)
        list(APPEND suites starter virtual-detector history)
    endif()
    if(NOT APPLE)
        # Metal has no binary64 shaders, so this package cannot be cooked there.
        set(RG2_TEST_PROFILES "[\"spirv\"]")
        if(WIN32)
            set(RG2_TEST_PROFILES "[\"dxil\"]")
        endif()
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/optical_path"
            "${staged}/optical_path")
        ludus_compile_render_graph(TARGET ${target} NAME cpu_parity_optical_path
            MANIFEST "${staged}/optical_path/main.lushader.json" RUNTIME_PACKAGE)
        list(APPEND packages optical_path)
    endif()
    foreach(package IN LISTS packages)
        cmake_path(GET cpu_parity_${package}_RUNTIME_PACKAGE PARENT_PATH package_directory)
        string(TOUPPER "${package}" package_definition)
        target_compile_definitions(${target} PRIVATE
            "LUDUS_CPU_PARITY_${package_definition}_DIRECTORY=\"${package_directory}\"")
    endforeach()

    set(helper "${CMAKE_CURRENT_BINARY_DIR}/cpu-parity/render-graph-helper")
    set(captures "${CMAKE_CURRENT_BINARY_DIR}/cpu-parity/captures")
    _ludus_stage_render_graph_helpers("${helper}")
    set(luslc "${LUDUS_LUSLC}")
    if(TARGET luslc)
        set(luslc "$<TARGET_FILE:luslc>")
        add_dependencies(${target} luslc)
    endif()
    add_test(NAME ludus_render_graph_cpu_parity_captures COMMAND
        "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_cpu_graph_captures.py"
        --compiler "${LUDUS_SLANG_COMPILER}" --helper "${helper}" --luslc "${luslc}" --output "${captures}")
    set_tests_properties(ludus_render_graph_cpu_parity_captures PROPERTIES
        LABELS "unit;graphics;render-graph" TIMEOUT 600 FIXTURES_SETUP ludus_render_graph_cpu_parity_captures)
    # The host test needs no device. The others compare one graph each, so a missing capability skips only the graph
    # that needs it.
    foreach(suite IN LISTS suites ITEMS host)
        add_test(NAME ludus_render_graph_cpu_parity_${suite} COMMAND ${target} "[cpu-parity][${suite}]" --durations yes)
        set_tests_properties(ludus_render_graph_cpu_parity_${suite} PROPERTIES
            LABELS "renderer;gpu;render-graph" TIMEOUT ${renderer_test_case_timeout_seconds} SKIP_RETURN_CODE 4
            FIXTURES_REQUIRED ludus_render_graph_cpu_parity_captures
            ENVIRONMENT "LUDUS_CPU_KERNEL_DIRECTORY=${captures}")
    endforeach()
    set_tests_properties(ludus_render_graph_cpu_parity_host PROPERTIES LABELS "unit;render-graph")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Mesa 25.2.8's llvmpipe loses the fraction of a large float64 at its 256-bit width on processors without
        # AVX-512: x - float64(int32(x)) is 0 for the graph's 116 million wavelengths. On 20 hosted machines every run
        # failed without AVX-512 and passed with it, and every run passed at 128 bits (run 52736232375). Other Vulkan
        # drivers ignore the variable.
        # The driver's shader cache does not record the width. Code cached at one width and run at the other gave the
        # wrong result above or crashed the starter test in every run (run 52920382250), so this test uses no cache.
        set_property(TEST ludus_render_graph_cpu_parity_float64 APPEND PROPERTY
            ENVIRONMENT "LP_NATIVE_VECTOR_WIDTH=128" "MESA_SHADER_CACHE_DISABLE=true")
    endif()
endfunction()

function(ludus_add_traversal_parity target)
    # One package per traversal strategy over the same callbacks; the GPU test compares their images.
    set(traversal_parity_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/traversal_parity")
    set(traversal_parity_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/traversal_parity")
    ludus_stage_render_graph_fixture("${traversal_parity_source}" "${traversal_parity_staged}")
    foreach(configuration IN ITEMS TriangleLoop ComputeBvh ${ARGN})
        string(TOLOWER "${configuration}" configuration_suffix)
        ludus_compile_render_graph(TARGET ${target} NAME rg2_traversal_parity_${configuration_suffix}
            MANIFEST "${traversal_parity_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_traversal_parity_${configuration_suffix}_RUNTIME_PACKAGE PARENT_PATH traversal_parity_package_directory)
        string(TOUPPER "${configuration}" configuration_definition)
        target_compile_definitions(${target} PRIVATE
            "LUDUS_RG3_TRAVERSAL_PARITY_${configuration_definition}_DIRECTORY=\"${traversal_parity_package_directory}\"")
    endforeach()
endfunction()

function(ludus_add_hybrid_shadows target)
    # RT2 hybrid shadows (tests/hybrid_shadow_tests.cpp) compare the built-in template's radiance with the default
    # graph and the RT1 reference, so this copy disables its ToneMap and exports clamped linear colour.
    set(hybrid_shadows_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/hybrid_shadows_linear")
    if(WIN32)
        ludus_stage_dxil_hybrid_shadows("${hybrid_shadows_staged}")
    else()
        ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/hybrid_shadows" "${hybrid_shadows_staged}")
    endif()
    ludus_disable_staged_tone_maps("${hybrid_shadows_staged}")
    ludus_compile_render_graph(TARGET ${target} NAME rg2_hybrid_shadows_linear
        MANIFEST "${hybrid_shadows_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_hybrid_shadows_linear_RUNTIME_PACKAGE PARENT_PATH hybrid_shadows_package_directory)
    target_compile_definitions(${target} PRIVATE
        LUDUS_RG3_HYBRID_SHADOWS_LINEAR_DIRECTORY="${hybrid_shadows_package_directory}")
endfunction()

# Windows: rg2 graphs authored for the dxil profile compile through the pinned DXC, cook into
# runtime packages whose stages decode to signed DXIL, and draw on Direct3D 12 (D6c). The
# portable RG2/RG3, RG4 pool and default-graph pixel suites run here on WARP in CI.
if(LUDUS_BUILD_TESTS AND WIN32 AND CMAKE_HOST_WIN32 AND LUDUS_DXC_DIRECTORY AND LUDUS_SLANG_COMPILER)
    find_package(Catch2 3 REQUIRED CONFIG)
    # The LUSL compute fixtures need no translated reference kernels. Run the same
    # readback checks on DXIL, with the adapter selected by windows_qualification.py.
    add_executable(ludus_renderer_render_tests)
    target_link_libraries(ludus_renderer_render_tests PRIVATE Ludus::GraphicsRhi
        Ludus::FoundationContainers Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_renderer_render_tests)
    ludus_enable_test_exceptions(ludus_renderer_render_tests)
    ludus_configure_win32_target(ludus_renderer_render_tests)
    ludus_attach_d3d12_agility(ludus_renderer_render_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
        "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
    add_test(NAME ludus_renderer_render_tests COMMAND ludus_renderer_render_tests "[lusl]" --durations yes)
    set_tests_properties(ludus_renderer_render_tests PROPERTIES
        LABELS "renderer;gpu;dxil" TIMEOUT "${renderer_test_case_timeout_seconds}")

    # The DXIL suites draw on Microsoft's packaged WARP 1.0.23 (ludus_attach_d3d12_warp, EngineD3D12Agility.cmake).
    # The hosted runners' system WARP hung or drew Atmosphere-lit opaque pixels black once the Atmosphere resolve
    # shader grew past about 134 KB of DXIL (issue 2674); 1.0.23 removed that WARP's control flow nesting limit of 64
    # and runs the deferred suites about eight times faster, which keeps the Windows Ninja job inside its hour. Two
    # depth-precision cases stay on the system WARP below, where 1.0.23 misses their tolerances.
    add_executable(ludus_render_graph_dxil_tests tests/render_graph_dxil_tests.cpp tests/render_graph_render_tests.cpp
        tests/render_graph_pool_render_tests.cpp tests/render_graph_default_render_tests.cpp
        tests/render_graph_hair_card_render_tests.cpp tests/render_graph_skin_render_tests.cpp
        tests/render_graph_atmosphere_render_tests.cpp tests/render_graph_cloud_validation_tests.cpp tests/render_graph_fog_tests.cpp
        tests/render_graph_dxil_warp_tests.cpp tests/render_graph_edge_record_tests.cpp
        tests/terrain_layers_render_tests.cpp tests/terrain_layers_oracle.cpp
        "$<TARGET_OBJECTS:ludus_renderer_earth_sky_quadrature>")
    # The D3D12 backend loads any WARP folder beside the running executable, so each WARP choice has its own
    # directory, apart from the default one, where an incremental build may still hold a staged WARP.
    set_target_properties(ludus_render_graph_dxil_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/dxil/packaged-warp")
    target_link_libraries(ludus_render_graph_dxil_tests PRIVATE Ludus::FoundationThreading Ludus::FoundationTime Ludus::GraphicsRenderer Ludus::FoundationContainers
        Ludus::FoundationMath Catch2::Catch2WithMain)
    target_compile_definitions(ludus_render_graph_dxil_tests PRIVATE LUDUS_TEST_DXIL=1)
    ludus_apply_project_defaults(ludus_render_graph_dxil_tests)
    ludus_enable_test_exceptions(ludus_render_graph_dxil_tests)
    ludus_configure_win32_target(ludus_render_graph_dxil_tests)
    ludus_attach_d3d12_warp(ludus_render_graph_dxil_tests)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_dxil_tests SHADERS renderer_composite
        renderer_flat renderer_output renderer_shadow renderer_clustered_authored_debug
        renderer_clustered_authored_debug_shadow)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_dxil_tests SHADERS renderer_skin_blur renderer_skin_composite)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_dxil_tests SHADERS renderer_atmosphere_display)
    ludus_compile_renderer_slang_baselines(ludus_render_graph_dxil_tests renderer_skin_blur renderer_skin_composite
        renderer_atmosphere_transmittance renderer_atmosphere_multiple renderer_atmosphere_sky
        renderer_atmosphere_display renderer_atmosphere_cloud_shadow renderer_atmosphere_deferred renderer_skin_deferred
        renderer_atmosphere_skin_deferred)
    set(RG2_TEST_PROFILES "[\"dxil\"]")
    ludus_add_render_graph_pixel_fixtures(ludus_render_graph_dxil_tests)
    ludus_add_native_edge_table_fixture(ludus_render_graph_dxil_tests)
    ludus_add_traversal_parity(ludus_render_graph_dxil_tests)
    ludus_add_hybrid_shadows(ludus_render_graph_dxil_tests)
    target_sources(ludus_render_graph_dxil_tests PRIVATE tests/hybrid_shadow_tests.cpp tests/reference_compute_tests.cpp)
    # Allow WARP to prepare the trace kernel on its first dispatch. Later samples
    # keep the renderer's warm limit. Leave the short raster cases on their own budget.
    set(renderer_test_warp_reference_cold_seconds 600)
    math(EXPR renderer_test_warp_reference_case_seconds "2 * ${renderer_test_warp_reference_cold_seconds} + 300")
    set_source_files_properties(tests/hybrid_shadow_tests.cpp PROPERTIES
        COMPILE_DEFINITIONS "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_reference_cold_gpu_timeout_seconds}")
    target_compile_definitions(ludus_render_graph_dxil_tests PRIVATE
        LUDUS_RENDERER_TEST_WARP_TRACE_TIMEOUT_SECONDS=${renderer_test_warp_reference_cold_seconds})
    set_source_files_properties(tests/reference_compute_tests.cpp PROPERTIES
        COMPILE_DEFINITIONS "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_warp_reference_cold_seconds}")
    set(reference_recipes renderer_reference renderer_reference_optical renderer_reference_reduce
        renderer_reference_repeat_closest renderer_reference_repeat_visibility renderer_reference_permuted)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_dxil_tests SHADERS renderer_lit renderer_lit_shadow
        ${reference_recipes})
    ludus_compile_renderer_slang_baselines(ludus_render_graph_dxil_tests ${reference_recipes})
    # Keep individual cases discoverable for focused runs. In hosted qualification the
    # production raw captures share one device. Each diagnostic compiles a distinct kernel.
    catch_discover_tests(ludus_render_graph_dxil_tests
        TEST_SPEC "[ray-traversal]"
        TEST_PREFIX "ludus_dxil_compute: " EXTRA_ARGS --durations yes
        PROPERTIES TIMEOUT ${renderer_test_case_timeout_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
    catch_discover_tests(ludus_render_graph_dxil_tests
        TEST_SPEC "[hybrid-shadows]~[.],GPU-compute raw AOVs match the CPU oracle*"
        TEST_PREFIX "ludus_dxil_reference: " EXTRA_ARGS --durations yes
        PROPERTIES TIMEOUT ${renderer_test_warp_reference_case_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
    add_test(NAME ludus_dxil_raw_oracles COMMAND ludus_render_graph_dxil_tests
        "~[rt1-diagnostic]GPU-compute raw AOVs match the CPU oracle*" --order decl --durations yes)
    set_tests_properties(ludus_dxil_raw_oracles PROPERTIES ENVIRONMENT "LUDUS_TEST_REUSE_RT1=1"
        LABELS "renderer;gpu;dxil" TIMEOUT 9000 FAIL_REGULAR_EXPRESSION "SKIPPED;skipped;capability-unavailable")
    # Structured-record edge parity (issue 3960); its CPU answers use the scene query oracle.
    target_link_libraries(ludus_render_graph_dxil_tests PRIVATE ludus_renderer_test_oracles ludus_test_files)
    ludus_add_edge_parity_fixture(ludus_render_graph_dxil_tests edge_hit Records)
    ludus_add_edge_parity_fixture(ludus_render_graph_dxil_tests edge_visibility Records RecordsLoop)
    ludus_add_default_render_graph_fixtures(ludus_render_graph_dxil_tests)
    target_link_libraries(ludus_render_graph_dxil_tests PRIVATE Ludus::ShaderDevelopment Ludus::FoundationTime)
    target_compile_definitions(ludus_render_graph_dxil_tests PRIVATE
        LUDUS_RG2_SURFACE_PACKAGE="${rg2_surface_RUNTIME_PACKAGE}"
        LUDUS_RG2_BOUND_PACKAGE="${rg2_bound_RUNTIME_PACKAGE}"
        LUDUS_RG2_BOUND_LUSL_PACKAGE="${rg2_bound_lusl_RUNTIME_PACKAGE}")
    # CTest runs the suite as Catch2 shards (declaration order, contiguous), each with its own deadline; a shard that
    # fails prints every case's duration. On the system WARP the suite grew past 600 s unsanitized and needed eight
    # shards; on WARP 1.0.23 the shards took under 70 s each (run 47056306384), and they stay eight so that MSVC
    # ASan keeps its margin. windows_qualification.py discovers the shards from their --shard-count and
    # --shard-index arguments.
    # Thanks to Catch2's authors, "Command line", test sharding:
    # https://github.com/catchorg/Catch2/blob/v3.4.0/docs/command-line.md#test-sharding
    set(render_graph_dxil_shard_count 8)
    set(render_graph_dxil_timeout_seconds 600)
    if(LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN)
        set(render_graph_dxil_timeout_seconds 1200)
    endif()
    math(EXPR render_graph_dxil_last_shard "${render_graph_dxil_shard_count} - 1")
    foreach(shard_index RANGE 0 ${render_graph_dxil_last_shard})
        add_test(NAME ludus_render_graph_dxil_tests_${shard_index} COMMAND ludus_render_graph_dxil_tests
            "~[skin-parity]~[deferred-shadow-parity]~[terrain-layers]~[reference-compute]~[ray-traversal]~[hybrid-shadows]" --shard-count ${render_graph_dxil_shard_count} --shard-index ${shard_index}
            --durations yes)
        set_tests_properties(ludus_render_graph_dxil_tests_${shard_index} PROPERTIES
            LABELS "unit;render-graph;dxil;gpu" TIMEOUT ${render_graph_dxil_timeout_seconds})
    endforeach()
    # Keep the terrain oracle with the forward/deferred case and its cooked graphs. Catch2 can
    # return success for a partial skip, which would leave the adapter unqualified.
    add_test(NAME ludus_renderer_terrain_layer_pixels COMMAND ludus_render_graph_dxil_tests
        "[terrain-layers]" --durations yes)
    set_tests_properties(ludus_renderer_terrain_layer_pixels PROPERTIES
        LABELS "unit;render-graph;dxil;gpu" TIMEOUT ${render_graph_dxil_timeout_seconds}
        FAIL_REGULAR_EXPRESSION "SKIPPED;skipped;capability-unavailable")
    # The LUSL skin parity case draws 13 skin scenes, each on its own device, and the deferred shadow case draws its
    # ten sections' scenes from both the LUSL and the Slang-original default graph. On the system WARP they took
    # 294 s and 478 s; each runs alone with its own deadline. Sanitized builds skip the deferred shadow's Slang half.
    add_test(NAME ludus_render_graph_dxil_skin_parity COMMAND ludus_render_graph_dxil_tests "[skin-parity]"
        --durations yes)
    set_tests_properties(ludus_render_graph_dxil_skin_parity PROPERTIES
        LABELS "unit;render-graph;dxil;gpu" TIMEOUT ${render_graph_dxil_timeout_seconds})
    set(render_graph_dxil_deferred_shadow_timeout_seconds 900)
    if(LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN)
        set(render_graph_dxil_deferred_shadow_timeout_seconds 1200)
    endif()
    add_test(NAME ludus_render_graph_dxil_deferred_shadow_parity COMMAND ludus_render_graph_dxil_tests
        "[deferred-shadow-parity]" --durations yes)
    set_tests_properties(ludus_render_graph_dxil_deferred_shadow_parity PROPERTIES
        LABELS "unit;render-graph;dxil;gpu" TIMEOUT ${render_graph_dxil_deferred_shadow_timeout_seconds})
    # The near directional doorway and the reverse-Z far-receiver cases stay on the system WARP: on WARP 1.0.23 the
    # doorway edge moved 0.2 against a 0.094 tolerance and the reverse-Z rebuild missed by 0.64 mm against 0.1 mm
    # (run 47065612063). They load the main suite's cooked default graph instead of cooking their own copies.
    add_executable(ludus_render_graph_dxil_system_warp_tests tests/directional_near_render_tests.cpp
        tests/render_graph_depth_precision_render_tests.cpp)
    set_target_properties(ludus_render_graph_dxil_system_warp_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/dxil/system-warp")
    target_link_libraries(ludus_render_graph_dxil_system_warp_tests PRIVATE Ludus::FoundationThreading
        Ludus::FoundationTime Ludus::FoundationFilesystem Ludus::GraphicsRenderer Ludus::FoundationContainers
        Ludus::FoundationMath Catch2::Catch2WithMain)
    target_include_directories(ludus_render_graph_dxil_system_warp_tests PRIVATE ../rhi/src
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_compile_definitions(ludus_render_graph_dxil_system_warp_tests PRIVATE LUDUS_TEST_DXIL=1)
    get_target_property(render_graph_dxil_definitions ludus_render_graph_dxil_tests COMPILE_DEFINITIONS)
    list(FILTER render_graph_dxil_definitions INCLUDE REGEX "^LUDUS_RG3_CLUSTERED_(DEFAULT|ZPREPASS)_DIRECTORY=")
    list(LENGTH render_graph_dxil_definitions render_graph_dxil_definition_count)
    if(NOT render_graph_dxil_definition_count EQUAL 2)
        message(FATAL_ERROR "The system-WARP DXIL suite needs the clustered Default and ZPrepass package directories "
            "that ludus_add_default_render_graph_fixtures publishes; found: ${render_graph_dxil_definitions}")
    endif()
    target_compile_definitions(ludus_render_graph_dxil_system_warp_tests PRIVATE ${render_graph_dxil_definitions})
    add_dependencies(ludus_render_graph_dxil_system_warp_tests ludus_render_graph_dxil_tests)
    ludus_apply_project_defaults(ludus_render_graph_dxil_system_warp_tests)
    ludus_enable_test_exceptions(ludus_render_graph_dxil_system_warp_tests)
    ludus_configure_win32_target(ludus_render_graph_dxil_system_warp_tests)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_dxil_system_warp_tests SHADERS renderer_composite)
    ludus_compile_shader(TARGET ludus_render_graph_dxil_system_warp_tests NAME rg2_depth_display RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/depth_display.slang" VERTEX VSMain FRAGMENT PSMain)
    ludus_compile_shader(TARGET ludus_render_graph_dxil_system_warp_tests NAME rg2_depth_bits RASTER
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/depth_bits.slang" VERTEX VSMain FRAGMENT PSMain)
    add_test(NAME ludus_render_graph_dxil_system_warp_tests COMMAND ludus_render_graph_dxil_system_warp_tests
        --durations yes)
    set_tests_properties(ludus_render_graph_dxil_system_warp_tests PROPERTIES
        LABELS "unit;render-graph;dxil;gpu" TIMEOUT ${render_graph_dxil_timeout_seconds})
    # These sources also run on Linux and macOS, whose main threads get 8 MiB of stack; Windows reserves 1 MiB. One
    # case's own frame takes 560 KB under AddressSanitizer (it holds RenderGraphPrograms and eighteen images), and the
    # rest did not hold the renderer and WARP: the MSVC ASan job overflowed (run 51381589642).
    foreach(dxil_suite IN ITEMS ludus_render_graph_dxil_tests ludus_render_graph_dxil_system_warp_tests)
        target_link_options(${dxil_suite} PRIVATE "LINKER:/STACK:8388608")
    endforeach()
    ludus_add_cpu_parity_tests()
    if(TARGET ludus-shader-worker)
        add_test(NAME ludus_shader_reload_gpu COMMAND "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tools/shader-worker/test_worker.py"
            --worker "$<TARGET_FILE:ludus-shader-worker>" --client "$<TARGET_FILE:ludus_shader_compiler_tests>"
            --renderer "$<TARGET_FILE:ludus_render_graph_dxil_tests>"
            --compiler "${LUDUS_SLANG_COMPILER}" --dxc "${LUDUS_DXC_DIRECTORY}" --luslc "$<TARGET_FILE:luslc>")
        set_tests_properties(ludus_shader_reload_gpu PROPERTIES LABELS "shader;renderer;gpu;dxil" TIMEOUT 180)
    endif()
endif()

if(TARGET ludus_renderer_render_tests)
    # LUSL GPU evidence: L5a's resource queries, atomics and barriers, and output parameters
    # initialized on entry, each beside its Slang equivalent
    # (docs/modules/tooling/shader-language.md#resources-and-bindings, #output-initializers). Slang's direct
    # Metal backend has no buffer-length query, so Apple builds compile the buffer queries through
    # SPIR-V and SPIRV-Cross, whose buffer-size table the Metal RHI binds.
    target_sources(ludus_renderer_render_tests PRIVATE tests/lusl_shared_memory_tests.cpp)
    foreach(kernel IN ITEMS queries buffer_queries atomics barriers outputs)
        set(kernel_profile)
        if(kernel STREQUAL "buffer_queries" AND APPLE)
            set(kernel_profile SOFTWARE_RAY_QUERIES)
        endif()
        foreach(language IN ITEMS lusl slang)
            ludus_compile_shader(TARGET ludus_renderer_render_tests NAME ${language}_${kernel} ${kernel_profile}
                SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/lusl_shared_memory/${kernel}.${language}" COMPUTE Main)
        endforeach()
    endforeach()
endif()

if(TARGET ludus_renderer_render_tests AND NOT WIN32)
    set(RG2_TEST_PROFILES "[\"spirv\", \"wgsl\"]")
    if(APPLE)
        set(RG2_TEST_PROFILES "[\"metal\", \"wgsl\"]")
    endif()
    ludus_add_render_graph_pixel_fixtures(ludus_renderer_render_tests)
    ludus_add_default_render_graph_fixtures(ludus_renderer_render_tests)
    # Qualify the shipping configurations including their authored presentation operations.
    foreach(configuration IN ITEMS Default ZPrepass)
        ludus_compile_render_graph(TARGET ludus_renderer_render_tests NAME separation_${configuration}
            MANIFEST "${default_render_graph}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET separation_${configuration}_RUNTIME_PACKAGE PARENT_PATH separation_directory)
        string(TOUPPER "${configuration}" configuration_constant)
        target_compile_definitions(ludus_renderer_render_tests PRIVATE
            LUDUS_DEPTH_SEPARATION_${configuration_constant}_DIRECTORY="${separation_directory}")
    endforeach()
    ludus_add_hybrid_shadows(ludus_renderer_render_tests)
    # RT2 area-light shadows (tests/hybrid_area_shadow_tests.cpp) read the tiled vbuffer NEE template's running mean as
    # clamped linear colour, so this copy disables its ToneMap and keeps its Accumulate node.
    set(tiled_nee_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/tiled_vbuffer_nee_linear")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/tiled_vbuffer_nee" "${tiled_nee_staged}")
    ludus_disable_staged_tone_maps("${tiled_nee_staged}")
    ludus_compile_render_graph(TARGET ludus_renderer_render_tests NAME rg2_tiled_vbuffer_nee_linear
        MANIFEST "${tiled_nee_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_tiled_vbuffer_nee_linear_RUNTIME_PACKAGE PARENT_PATH tiled_nee_package_directory)
    target_compile_definitions(ludus_renderer_render_tests PRIVATE
        LUDUS_RG3_TILED_VBUFFER_NEE_LINEAR_DIRECTORY="${tiled_nee_package_directory}")
    # RT2 reflections (tests/hybrid_reflection_tests.cpp tests/hybrid_indirect_diffuse_tests.cpp) read the hybrid reflections template's running mean as
    # clamped linear colour, so this copy disables its ToneMap and keeps its Accumulate node.
    set(hybrid_reflections_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/hybrid_reflections_linear")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/hybrid_reflections"
        "${hybrid_reflections_staged}")
    ludus_disable_staged_tone_maps("${hybrid_reflections_staged}")
    ludus_compile_render_graph(TARGET ludus_renderer_render_tests NAME rg2_hybrid_reflections_linear
        MANIFEST "${hybrid_reflections_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_hybrid_reflections_linear_RUNTIME_PACKAGE PARENT_PATH hybrid_reflections_package_directory)
    target_compile_definitions(ludus_renderer_render_tests PRIVATE
        LUDUS_RG3_HYBRID_REFLECTIONS_LINEAR_DIRECTORY="${hybrid_reflections_package_directory}")
    set(indirect_diffuse_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/hybrid_indirect_diffuse")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/hybrid_indirect_diffuse"
        "${indirect_diffuse_staged}")
    ludus_compile_render_graph(TARGET ludus_renderer_render_tests NAME rg2_hybrid_indirect_diffuse
        MANIFEST "${indirect_diffuse_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_hybrid_indirect_diffuse_RUNTIME_PACKAGE PARENT_PATH indirect_diffuse_package_directory)
    target_compile_definitions(ludus_renderer_render_tests PRIVATE
        LUDUS_RG3_HYBRID_INDIRECT_DIFFUSE_DIRECTORY="${indirect_diffuse_package_directory}")
    if(TARGET ludus-shader-worker AND NOT WIN32)
        add_test(NAME ludus_shader_reload_gpu COMMAND "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tools/shader-worker/test_worker.py"
            --worker "$<TARGET_FILE:ludus-shader-worker>" --client "$<TARGET_FILE:ludus_shader_compiler_tests>"
            --renderer "$<TARGET_FILE:ludus_renderer_render_tests>" --luslc "$<TARGET_FILE:luslc>")
        set_tests_properties(ludus_shader_reload_gpu PROPERTIES LABELS "shader;renderer;gpu" TIMEOUT 120)
    endif()
endif()

if(TARGET ludus_renderer_render_tests AND NOT WIN32)
    add_executable(ludus_wave_graph_tests tests/wave_tracing_graph_tests.cpp tests/wave_scene_graph_tests.cpp)
    target_link_libraries(ludus_wave_graph_tests PRIVATE ludus_renderer_test_oracles Ludus::FoundationThreading Ludus::GraphicsRenderer Ludus::Resources Ludus::Content
        Ludus::FoundationStrings Ludus::FoundationFilesystem Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_wave_graph_tests)
    ludus_enable_test_exceptions(ludus_wave_graph_tests)
    ludus_add_software_vulkan_thread_stack(ludus_wave_graph_tests)
    ludus_compile_renderer_shaders(TARGET ludus_wave_graph_tests SHADERS renderer_composite)
    set(wave_graph_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_graph")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wave_aperture" "${wave_graph_staged}")
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_graph
        MANIFEST "${wave_graph_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_graph_RUNTIME_PACKAGE PARENT_PATH wave_graph_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE LUDUS_WAVE_TEMPLATE_DIRECTORY="${wave_graph_directory}")
    set(wave_scene_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_graph")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/wave_tracing" "${wave_scene_staged}")
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_graph
        MANIFEST "${wave_scene_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_graph_RUNTIME_PACKAGE PARENT_PATH wave_scene_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE LUDUS_WAVE_SCENE_TEMPLATE_DIRECTORY="${wave_scene_directory}")
    set(wave_scene_transport_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_transport")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/wave_tracing"
        "${wave_scene_transport_staged}")
    configure_file(render_graphs/wave_tracing/transport.lurender.json
        "${wave_scene_transport_staged}/main.lurender.json" COPYONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_geometric_rgb
        MANIFEST "${wave_scene_transport_staged}/main.lushader.json" CONFIGURATION GeometricRgb RUNTIME_PACKAGE)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_single_wavelength
        MANIFEST "${wave_scene_transport_staged}/main.lushader.json" CONFIGURATION SingleWavelengthWave RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_geometric_rgb_RUNTIME_PACKAGE PARENT_PATH wave_scene_geometric_rgb_directory)
    cmake_path(GET wave_scene_single_wavelength_RUNTIME_PACKAGE PARENT_PATH wave_scene_single_wavelength_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_GEOMETRIC_RGB_DIRECTORY="${wave_scene_geometric_rgb_directory}"
        LUDUS_WAVE_SCENE_SINGLE_WAVELENGTH_DIRECTORY="${wave_scene_single_wavelength_directory}")
    # The same template with WT_OPTICAL_CONNECTION set to each edge operator, so the graph tests run the UTD (1),
    # Fraunhofer (2) and multiple-edge UTD (3) edge connections.
    set(wave_scene_template "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/wave_tracing")
    file(READ "${wave_scene_template}/main.lushader.json.in" wave_scene_manifest)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wave_scene_template}/main.lushader.json.in")
    foreach(wave_scene_variant IN ITEMS "utd;1;UTD" "fraunhofer;2;FRAUNHOFER" "utd_multiple;3;UTD_MULTIPLE")
        list(GET wave_scene_variant 0 wave_scene_variant_name)
        list(GET wave_scene_variant 1 wave_scene_variant_value)
        list(GET wave_scene_variant 2 wave_scene_variant_macro)
        set(wave_scene_variant_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_${wave_scene_variant_name}_graph")
        ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_variant_staged}")
        string(REGEX REPLACE "(\"WT_OPTICAL_CONNECTION\"[^}]*\"value\": )0" "\\1${wave_scene_variant_value}"
            wave_scene_variant_manifest "${wave_scene_manifest}")
        if(wave_scene_variant_manifest STREQUAL wave_scene_manifest)
            message(FATAL_ERROR "The wave-tracing template no longer declares WT_OPTICAL_CONNECTION with value 0; "
                "update the edge-connection graph variants in ${CMAKE_CURRENT_LIST_FILE}.")
        endif()
        file(CONFIGURE OUTPUT "${wave_scene_variant_staged}/main.lushader.json" CONTENT "${wave_scene_variant_manifest}"
            @ONLY)
        ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_${wave_scene_variant_name}_graph
            MANIFEST "${wave_scene_variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET wave_scene_${wave_scene_variant_name}_graph_RUNTIME_PACKAGE PARENT_PATH
            wave_scene_variant_directory)
        target_compile_definitions(ludus_wave_graph_tests PRIVATE
            LUDUS_WAVE_SCENE_${wave_scene_variant_macro}_TEMPLATE_DIRECTORY="${wave_scene_variant_directory}")
    endforeach()
    # The same template with WT_BIDIRECTIONAL 1, so the graph tests compare the bidirectional estimate with the
    # shipped camera-subpath one.
    set(wave_scene_bidirectional_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_bidirectional_graph")
    ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_bidirectional_staged}")
    string(REGEX REPLACE "(\"WT_BIDIRECTIONAL\"[^}]*\"value\": )0" "\\11" wave_scene_bidirectional_manifest
        "${wave_scene_manifest}")
    if(wave_scene_bidirectional_manifest STREQUAL wave_scene_manifest)
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_BIDIRECTIONAL with value 0; "
            "update the bidirectional graph variant in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    file(CONFIGURE OUTPUT "${wave_scene_bidirectional_staged}/main.lushader.json"
        CONTENT "${wave_scene_bidirectional_manifest}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_bidirectional_graph
        MANIFEST "${wave_scene_bidirectional_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_bidirectional_graph_RUNTIME_PACKAGE PARENT_PATH wave_scene_bidirectional_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_BIDIRECTIONAL_TEMPLATE_DIRECTORY="${wave_scene_bidirectional_directory}")
    # Scalar cooks (WT_POLARIZATION 0) with camera subpaths (0), light vertices (1) and light subpaths (2), which
    # estimate scalar transport only, so the graph tests compare WT_BIDIRECTIONAL 2 with both shipped strategies.
    string(REGEX REPLACE "(\"WT_POLARIZATION\"[^}]*\"value\": )1" "\\10" wave_scene_scalar_manifest
        "${wave_scene_manifest}")
    if(wave_scene_scalar_manifest STREQUAL wave_scene_manifest)
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_POLARIZATION with value 1; "
            "update the scalar graph variants in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    foreach(wave_scene_variant IN ITEMS "scalar;0;SCALAR" "scalar_bidirectional;1;SCALAR_BIDIRECTIONAL"
                                        "light_subpaths;2;LIGHT_SUBPATHS")
        list(GET wave_scene_variant 0 wave_scene_variant_name)
        list(GET wave_scene_variant 1 wave_scene_variant_value)
        list(GET wave_scene_variant 2 wave_scene_variant_macro)
        set(wave_scene_variant_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_${wave_scene_variant_name}_graph")
        ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_variant_staged}")
        string(REGEX REPLACE "(\"WT_BIDIRECTIONAL\"[^}]*\"value\": )0" "\\1${wave_scene_variant_value}"
            wave_scene_variant_manifest "${wave_scene_scalar_manifest}")
        file(CONFIGURE OUTPUT "${wave_scene_variant_staged}/main.lushader.json"
            CONTENT "${wave_scene_variant_manifest}" @ONLY)
        ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_${wave_scene_variant_name}_graph
            MANIFEST "${wave_scene_variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET wave_scene_${wave_scene_variant_name}_graph_RUNTIME_PACKAGE PARENT_PATH
            wave_scene_variant_directory)
        target_compile_definitions(ludus_wave_graph_tests PRIVATE
            LUDUS_WAVE_SCENE_${wave_scene_variant_macro}_TEMPLATE_DIRECTORY="${wave_scene_variant_directory}")
    endforeach()
    # WT_BIDIRECTIONAL 1 with WT_OPTICAL_CONNECTION 3, which fits because the template links one kernel per ray program.
    set(wave_scene_multiple_bidirectional_staged
        "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_utd_multiple_bidirectional_graph")
    ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_multiple_bidirectional_staged}")
    string(REGEX REPLACE "(\"WT_OPTICAL_CONNECTION\"[^}]*\"value\": )0" "\\13"
        wave_scene_multiple_bidirectional_manifest "${wave_scene_bidirectional_manifest}")
    if(wave_scene_multiple_bidirectional_manifest STREQUAL wave_scene_bidirectional_manifest)
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_OPTICAL_CONNECTION with value 0; "
            "update the multiple-edge bidirectional graph variant in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    file(CONFIGURE OUTPUT "${wave_scene_multiple_bidirectional_staged}/main.lushader.json"
        CONTENT "${wave_scene_multiple_bidirectional_manifest}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_utd_multiple_bidirectional_graph
        MANIFEST "${wave_scene_multiple_bidirectional_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_utd_multiple_bidirectional_graph_RUNTIME_PACKAGE PARENT_PATH
        wave_scene_multiple_bidirectional_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_UTD_MULTIPLE_BIDIRECTIONAL_TEMPLATE_DIRECTORY="${wave_scene_multiple_bidirectional_directory}")
    # The UTD template at a 1 mm optical wavelength, with classical (0) and wave-aware (1) light points, so the graph
    # tests compare WT_WAVE_SAMPLING 1 with the classical proposal on a double slit.
    string(REGEX REPLACE "(\"WT_OPTICAL_CONNECTION\"[^}]*\"value\": )0" "\\11" wave_scene_slit_manifest
        "${wave_scene_manifest}")
    string(REGEX REPLACE "(\"WT_WAVELENGTH_NANOMETERS\"[^}]*\"value\": )550" "\\11000000" wave_scene_slit_manifest
        "${wave_scene_slit_manifest}")
    foreach(wave_scene_variant IN ITEMS "utd_slit;0;UTD_SLIT" "utd_slit_wave_sampling;1;UTD_SLIT_WAVE_SAMPLING")
        list(GET wave_scene_variant 0 wave_scene_variant_name)
        list(GET wave_scene_variant 1 wave_scene_variant_value)
        list(GET wave_scene_variant 2 wave_scene_variant_macro)
        set(wave_scene_variant_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_${wave_scene_variant_name}_graph")
        ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_variant_staged}")
        string(REGEX REPLACE "(\"WT_WAVE_SAMPLING\"[^}]*\"value\": )0" "\\1${wave_scene_variant_value}"
            wave_scene_variant_manifest "${wave_scene_slit_manifest}")
        if(NOT wave_scene_variant_manifest MATCHES "\"WT_WAVE_SAMPLING\"[^}]*\"value\": ${wave_scene_variant_value}"
           OR NOT wave_scene_variant_manifest MATCHES "\"WT_WAVELENGTH_NANOMETERS\"[^}]*\"value\": 1000000"
           OR NOT wave_scene_variant_manifest MATCHES "\"WT_OPTICAL_CONNECTION\"[^}]*\"value\": 1")
            message(FATAL_ERROR "The wave-tracing template no longer declares WT_OPTICAL_CONNECTION 0, "
                "WT_WAVELENGTH_NANOMETERS 550 and WT_WAVE_SAMPLING 0; update the slit graph variants in "
                "${CMAKE_CURRENT_LIST_FILE}.")
        endif()
        file(CONFIGURE OUTPUT "${wave_scene_variant_staged}/main.lushader.json" CONTENT "${wave_scene_variant_manifest}"
            @ONLY)
        ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_${wave_scene_variant_name}_graph
            MANIFEST "${wave_scene_variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET wave_scene_${wave_scene_variant_name}_graph_RUNTIME_PACKAGE PARENT_PATH
            wave_scene_variant_directory)
        target_compile_definitions(ludus_wave_graph_tests PRIVATE
            LUDUS_WAVE_SCENE_${wave_scene_variant_macro}_TEMPLATE_DIRECTORY="${wave_scene_variant_directory}")
    endforeach()
    # The shipped template between crossed polarizers: a polarizer along world x on every light and a camera analyzer at
    # 90 degrees, so the graph tests compare polarimetric measurements with the shipped unpolarized cook.
    set(wave_scene_polarizers_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_crossed_polarizers_graph")
    ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_polarizers_staged}")
    string(REGEX REPLACE "(\"WT_LIGHT_POLARIZER\"[^}]*\"value\": )0" "\\11" wave_scene_polarizers_manifest
        "${wave_scene_manifest}")
    string(REGEX REPLACE "(\"WT_CAMERA_POLARIZER\"[^}]*\"value\": )0" "\\11" wave_scene_polarizers_manifest
        "${wave_scene_polarizers_manifest}")
    string(REGEX REPLACE "(\"WT_CAMERA_POLARIZER_DEGREES\"[^}]*\"value\": )0" "\\190" wave_scene_polarizers_manifest
        "${wave_scene_polarizers_manifest}")
    if(NOT wave_scene_polarizers_manifest MATCHES "\"WT_LIGHT_POLARIZER\"[^}]*\"value\": 1"
       OR NOT wave_scene_polarizers_manifest MATCHES "\"WT_CAMERA_POLARIZER\"[^}]*\"value\": 1"
       OR NOT wave_scene_polarizers_manifest MATCHES "\"WT_CAMERA_POLARIZER_DEGREES\"[^}]*\"value\": 90"
       OR NOT wave_scene_polarizers_manifest MATCHES "\"WT_POLARIZATION\"[^}]*\"value\": 1")
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_POLARIZATION 1 and unset polarizers; "
            "update the crossed-polarizer graph variant in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    file(CONFIGURE OUTPUT "${wave_scene_polarizers_staged}/main.lushader.json"
        CONTENT "${wave_scene_polarizers_manifest}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_crossed_polarizers_graph
        MANIFEST "${wave_scene_polarizers_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_crossed_polarizers_graph_RUNTIME_PACKAGE PARENT_PATH wave_scene_polarizers_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_CROSSED_POLARIZERS_TEMPLATE_DIRECTORY="${wave_scene_polarizers_directory}")
    # UTD edges (WT_OPTICAL_CONNECTION 1) with WT_EDGE_BOUNDARY 1, so the graph tests compare conducting edges with the
    # absorbing UTD cook (issue #2956).
    set(wave_scene_conducting_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_utd_conducting_graph")
    ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_conducting_staged}")
    string(REGEX REPLACE "(\"WT_OPTICAL_CONNECTION\"[^}]*\"value\": )0" "\\11" wave_scene_conducting_manifest
        "${wave_scene_manifest}")
    string(REGEX REPLACE "(\"WT_EDGE_BOUNDARY\"[^}]*\"value\": )0" "\\11" wave_scene_conducting_manifest
        "${wave_scene_conducting_manifest}")
    if(NOT wave_scene_conducting_manifest MATCHES "\"WT_OPTICAL_CONNECTION\"[^}]*\"value\": 1"
       OR NOT wave_scene_conducting_manifest MATCHES "\"WT_EDGE_BOUNDARY\"[^}]*\"value\": 1")
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_OPTICAL_CONNECTION 0 and "
            "WT_EDGE_BOUNDARY 0; update the conducting graph variant in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    file(CONFIGURE OUTPUT "${wave_scene_conducting_staged}/main.lushader.json"
        CONTENT "${wave_scene_conducting_manifest}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_utd_conducting_graph
        MANIFEST "${wave_scene_conducting_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_utd_conducting_graph_RUNTIME_PACKAGE PARENT_PATH wave_scene_conducting_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_UTD_CONDUCTING_TEMPLATE_DIRECTORY="${wave_scene_conducting_directory}")
    # The crossed-polarizer variant with a 1 mm quartz plate at 45 degrees in front of the analyzer
    # (render-graph-authoring.md, "Birefringent plate"): its retardance changes by many turns across the spectrum.
    set(wave_scene_plate_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_birefringent_plate_graph")
    ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_plate_staged}")
    string(REGEX REPLACE "(\"WT_PLATE\"[^}]*\"value\": )0" "\\11" wave_scene_plate_manifest
        "${wave_scene_polarizers_manifest}")
    string(REGEX REPLACE "(\"WT_PLATE_THICKNESS_MICROMETERS\"[^}]*\"value\": )30" "\\11000"
        wave_scene_plate_manifest "${wave_scene_plate_manifest}")
    if(NOT wave_scene_plate_manifest MATCHES "\"WT_PLATE\"[^}]*\"value\": 1"
       OR NOT wave_scene_plate_manifest MATCHES "\"WT_PLATE_THICKNESS_MICROMETERS\"[^}]*\"value\": 1000"
       OR NOT wave_scene_plate_manifest MATCHES "\"WT_PLATE_AXIS_DEGREES\"[^}]*\"value\": 45"
       OR NOT wave_scene_plate_manifest MATCHES "\"WT_SPECTRUM\"[^}]*\"value\": 1")
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_PLATE 0, a 30 um plate at 45 degrees and "
            "WT_SPECTRUM 1; update the birefringent-plate graph variant in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    file(CONFIGURE OUTPUT "${wave_scene_plate_staged}/main.lushader.json"
        CONTENT "${wave_scene_plate_manifest}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_birefringent_plate_graph
        MANIFEST "${wave_scene_plate_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_birefringent_plate_graph_RUNTIME_PACKAGE PARENT_PATH wave_scene_plate_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_BIREFRINGENT_PLATE_TEMPLATE_DIRECTORY="${wave_scene_plate_directory}")
    # The shipped template between right-circular polarizers (issue #2957): a right-circular polarizer on every light
    # and a right-circular camera analyzer, so the graph tests check that a mirror at normal incidence flips the
    # handedness that the analyzer then extinguishes.
    set(wave_scene_circular_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_scene_circular_polarizers_graph")
    ludus_stage_render_graph_inputs("${wave_scene_template}" "${wave_scene_circular_staged}")
    string(REGEX REPLACE "(\"WT_LIGHT_POLARIZER\"[^}]*\"value\": )0" "\\11" wave_scene_circular_manifest
        "${wave_scene_manifest}")
    string(REGEX REPLACE "(\"WT_CAMERA_POLARIZER\"[^}]*\"value\": )0" "\\11" wave_scene_circular_manifest
        "${wave_scene_circular_manifest}")
    string(REGEX REPLACE "(\"WT_LIGHT_POLARIZER_ELLIPTICITY_DEGREES\"[^}]*\"value\": )0" "\\145"
        wave_scene_circular_manifest "${wave_scene_circular_manifest}")
    string(REGEX REPLACE "(\"WT_CAMERA_POLARIZER_ELLIPTICITY_DEGREES\"[^}]*\"value\": )0" "\\145"
        wave_scene_circular_manifest "${wave_scene_circular_manifest}")
    if(NOT wave_scene_circular_manifest MATCHES "\"WT_LIGHT_POLARIZER\"[^}]*\"value\": 1"
       OR NOT wave_scene_circular_manifest MATCHES "\"WT_CAMERA_POLARIZER\"[^}]*\"value\": 1"
       OR NOT wave_scene_circular_manifest MATCHES "\"WT_LIGHT_POLARIZER_ELLIPTICITY_DEGREES\"[^}]*\"value\": 45"
       OR NOT wave_scene_circular_manifest MATCHES "\"WT_CAMERA_POLARIZER_ELLIPTICITY_DEGREES\"[^}]*\"value\": 45"
       OR NOT wave_scene_circular_manifest MATCHES "\"WT_POLARIZATION\"[^}]*\"value\": 1")
        message(FATAL_ERROR "The wave-tracing template no longer declares WT_POLARIZATION 1, unset polarizers and zero "
            "ellipticities; update the circular-polarizer graph variant in ${CMAKE_CURRENT_LIST_FILE}.")
    endif()
    file(CONFIGURE OUTPUT "${wave_scene_circular_staged}/main.lushader.json"
        CONTENT "${wave_scene_circular_manifest}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_wave_graph_tests NAME wave_scene_circular_polarizers_graph
        MANIFEST "${wave_scene_circular_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET wave_scene_circular_polarizers_graph_RUNTIME_PACKAGE PARENT_PATH wave_scene_circular_directory)
    target_compile_definitions(ludus_wave_graph_tests PRIVATE
        LUDUS_WAVE_SCENE_CIRCULAR_POLARIZERS_TEMPLATE_DIRECTORY="${wave_scene_circular_directory}")
    # Every template correctness case gets its own bounded acceptance deadline.
    catch_discover_tests(ludus_wave_graph_tests TEST_SPEC "~[.]" TEST_PREFIX "ludus_wave_graph_pixels: "
        TEST_LIST LUDUS_WAVE_GRAPH_CASES EXTRA_ARGS --durations yes
        PROPERTIES TIMEOUT ${renderer_test_template_timeout_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
    set(wave_graph_labels_file "${CMAKE_CURRENT_BINARY_DIR}/wave_graph_labels.cmake")
    file(WRITE "${wave_graph_labels_file}"
        "if(LUDUS_WAVE_GRAPH_CASES)\n"
        "    set_tests_properties(\${LUDUS_WAVE_GRAPH_CASES} PROPERTIES LABELS \"${renderer_reference_labels}\")\n"
        "endif()\n")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${wave_graph_labels_file}")
    if(LUDUS_SLANG_COMPILER)
        add_executable(ludus_wave_camera_aperture_gpu_tests tests/wave_camera_aperture_gpu_tests.cpp)
        target_link_libraries(ludus_wave_camera_aperture_gpu_tests PRIVATE Ludus::FoundationThreading
            Ludus::GraphicsRenderer Ludus::FoundationFilesystem Ludus::FoundationTime Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_wave_camera_aperture_gpu_tests)
        ludus_enable_test_exceptions(ludus_wave_camera_aperture_gpu_tests)
        ludus_add_software_vulkan_thread_stack(ludus_wave_camera_aperture_gpu_tests)
        ludus_compile_renderer_shaders(TARGET ludus_wave_camera_aperture_gpu_tests SHADERS
            renderer_composite wave_camera_aperture_psf wave_camera_aperture_convolve wave_camera_aperture_ensemble)
        set(wave_camera_aperture_scene_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/wave_camera_aperture_scene")
        ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/wave_tracing"
            "${wave_camera_aperture_scene_staged}")
        ludus_compile_render_graph(TARGET ludus_wave_camera_aperture_gpu_tests NAME wave_camera_aperture_scene
            MANIFEST "${wave_camera_aperture_scene_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET wave_camera_aperture_scene_RUNTIME_PACKAGE PARENT_PATH wave_camera_aperture_scene_directory)
        target_compile_definitions(ludus_wave_camera_aperture_gpu_tests PRIVATE
            LUDUS_WAVE_SCENE_TEMPLATE_DIRECTORY="${wave_camera_aperture_scene_directory}"
            "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_reference_cold_gpu_timeout_seconds}")
        catch_discover_tests(ludus_wave_camera_aperture_gpu_tests TEST_SPEC "[reference-compute]"
            TEST_PREFIX "ludus_wave_camera_aperture_gpu: " TEST_LIST LUDUS_WAVE_CAMERA_APERTURE_GPU_CASES
            EXTRA_ARGS --durations yes
            PROPERTIES TIMEOUT ${renderer_test_template_timeout_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
        set(wave_camera_aperture_labels_file "${CMAKE_CURRENT_BINARY_DIR}/wave_camera_aperture_labels.cmake")
        file(WRITE "${wave_camera_aperture_labels_file}"
            "if(LUDUS_WAVE_CAMERA_APERTURE_GPU_CASES)\n"
            "    set_tests_properties(\${LUDUS_WAVE_CAMERA_APERTURE_GPU_CASES} PROPERTIES LABELS \"${renderer_reference_labels}\")\n"
            "endif()\n")
        set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${wave_camera_aperture_labels_file}")
    endif()
    add_executable(ludus_metropolis_graph_tests tests/metropolis_graph_tests.cpp)
    target_link_libraries(ludus_metropolis_graph_tests PRIVATE Ludus::GraphicsRenderer
        Ludus::FoundationFilesystem Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_metropolis_graph_tests)
    ludus_enable_test_exceptions(ludus_metropolis_graph_tests)
    ludus_compile_renderer_shaders(TARGET ludus_metropolis_graph_tests SHADERS renderer_composite)
    set(mh_graph_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/mh_graph")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/rao_blackwell_mh" "${mh_graph_staged}")
    ludus_compile_render_graph(TARGET ludus_metropolis_graph_tests NAME mh_graph
        MANIFEST "${mh_graph_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET mh_graph_RUNTIME_PACKAGE PARENT_PATH mh_graph_directory)
    target_compile_definitions(ludus_metropolis_graph_tests PRIVATE LUDUS_MH_TEMPLATE_DIRECTORY="${mh_graph_directory}")
    ludus_compile_render_graph(TARGET ludus_metropolis_graph_tests NAME jump_restore_graph
        MANIFEST "${mh_graph_staged}/main.lushader.json" CONFIGURATION JumpRestore RUNTIME_PACKAGE)
    cmake_path(GET jump_restore_graph_RUNTIME_PACKAGE PARENT_PATH jump_restore_graph_directory)
    target_compile_definitions(ludus_metropolis_graph_tests PRIVATE LUDUS_JR_TEMPLATE_DIRECTORY="${jump_restore_graph_directory}")
    # One cold MH and Jump Restore capture: 163 s, then over 180 s, under ASan on lavapipe
    # (batches 44798972441, 44830871804). Use the renderer's sanitizer-aware case budget.
    add_test(NAME ludus_metropolis_graph_pixels COMMAND ludus_metropolis_graph_tests --durations yes)
    set_tests_properties(ludus_metropolis_graph_pixels PROPERTIES LABELS "renderer;gpu"
        TIMEOUT ${renderer_test_case_timeout_seconds})
    ludus_add_cpu_parity_tests()
    add_executable(ludus_render_graph_ray_tests tests/render_graph_ray_tests.cpp tests/guided_fg_image_fixture.cpp)
    target_link_libraries(ludus_render_graph_ray_tests PRIVATE ludus_renderer_test_oracles Ludus::FoundationThreading Ludus::GraphicsRenderer
        Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::SceneSource Catch2::Catch2WithMain)
    # The engine's test scene files, which the scene-source checks compare with the fixtures.
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE LUDUS_TEST_SCENES_DIR="${PROJECT_SOURCE_DIR}/tests/scenes")
    ludus_apply_project_defaults(ludus_render_graph_ray_tests)
    ludus_enable_test_exceptions(ludus_render_graph_ray_tests)
    ludus_add_software_vulkan_thread_stack(ludus_render_graph_ray_tests)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_ray_tests SHADERS renderer_composite)
    set(ray_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/raytracing")
    set(ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/raytracing")
    ludus_stage_render_graph_fixture("${ray_source}" "${ray_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_raytracing
        MANIFEST "${ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_raytracing_RUNTIME_PACKAGE PARENT_PATH ray_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_RAYTRACING_DIRECTORY="${ray_package_directory}")
    # The same graph with its ray callbacks written in LUSL; the test compares their pixels.
    set(ray_lusl_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/raytracing_lusl")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/raytracing_lusl" "${ray_lusl_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_raytracing_lusl
        MANIFEST "${ray_lusl_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_raytracing_lusl_RUNTIME_PACKAGE PARENT_PATH ray_lusl_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_RAYTRACING_LUSL_DIRECTORY="${ray_lusl_package_directory}")
    # A LUSL miss callback whose color reports LUSL's defined behavior as computed on the GPU.
    set(lusl_semantics_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/lusl_semantics")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/lusl_semantics" "${lusl_semantics_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_lusl_semantics
        MANIFEST "${lusl_semantics_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_lusl_semantics_RUNTIME_PACKAGE PARENT_PATH lusl_semantics_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_LUSL_SEMANTICS_DIRECTORY="${lusl_semantics_package_directory}")
    if(LUDUS_BUILD_FLAVOR MATCHES "^(Debug|Development)$")
        set(lusl_bounds_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/lusl_bounds")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/lusl_semantics"
            "${lusl_bounds_staged}" miss.lusl)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/lusl_bounds_miss.lusl"
            "${lusl_bounds_staged}/main_shaders/miss.lusl" COPYONLY)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_lusl_bounds
            MANIFEST "${lusl_bounds_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_lusl_bounds_RUNTIME_PACKAGE PARENT_PATH lusl_bounds_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            LUDUS_RG3_LUSL_BOUNDS_DIRECTORY="${lusl_bounds_package_directory}")
    endif()
    # The L2 material permutation, written with Slang interfaces and with LUSL concepts; the test
    # compares their pixels.
    foreach(permutation IN ITEMS material_permutation material_permutation_lusl)
        string(TOUPPER "${permutation}" permutation_macro)
        set(permutation_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${permutation}")
        ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/${permutation}" "${permutation_staged}")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_${permutation}
            MANIFEST "${permutation_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_${permutation}_RUNTIME_PACKAGE PARENT_PATH permutation_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            LUDUS_RG3_${permutation_macro}_DIRECTORY="${permutation_package_directory}")
    endforeach()
    set(visibility_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/visibility")
    set(visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/visibility")
    ludus_stage_render_graph_fixture("${visibility_source}" "${visibility_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_visibility
        MANIFEST "${visibility_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_visibility_RUNTIME_PACKAGE PARENT_PATH visibility_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_VISIBILITY_DIRECTORY="${visibility_package_directory}")
    # An opaque Clear producer and a masked Load producer write one visibility pair for a software resolve.
    set(masked_visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/masked_visibility")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/masked_visibility"
        "${masked_visibility_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_masked_visibility
        MANIFEST "${masked_visibility_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_masked_visibility_RUNTIME_PACKAGE PARENT_PATH masked_visibility_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_MASKED_VISIBILITY_DIRECTORY="${masked_visibility_package_directory}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_visibility_ordinary
        MANIFEST "${visibility_staged}/main.lushader.json" CONFIGURATION Ordinary RUNTIME_PACKAGE)
    cmake_path(GET rg2_visibility_ordinary_RUNTIME_PACKAGE PARENT_PATH visibility_ordinary_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_VISIBILITY_ORDINARY_DIRECTORY="${visibility_ordinary_package_directory}")
    foreach(template_directory IN ITEMS visibility_buffer visibility_secondary_rays hybrid_shadows hybrid_reflections
            hybrid_indirect_diffuse tiled_vbuffer_nee compute_ray_tracing virtual_detector
            simple_compute_ray_tracing veach_guibas_mis line_sampling ris_projected_solid_angle salesin_jarosz_lines
            polygonal_light_sampling slice_sampling_luminaire rough_pair_slice steinberg_plt steinberg_physical_optics wave_tracing restir_gi rao_blackwell_mh guided_restir_fg_plus conditional_restir one_more_vertex_nee light_transformer)
        set(template_source "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/${template_directory}")
        set(template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${template_directory}_template")
        ludus_stage_render_graph_fixture("${template_source}" "${template_staged}")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_${template_directory}_template"
            MANIFEST "${template_staged}/main.lushader.json" RUNTIME_PACKAGE)
        set(template_package "rg2_${template_directory}_template_RUNTIME_PACKAGE")
        cmake_path(GET ${template_package} PARENT_PATH template_package_directory)
        string(TOUPPER "${template_directory}" template_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_${template_definition}_TEMPLATE_DIRECTORY=\"${template_package_directory}\"")
    endforeach()
    # Both starters share the visibility raster library and shader sources.
    set(resolve_source "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/visibility_buffer")
    set(resolve_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/opaque_material_resolve")
    ludus_stage_render_graph_inputs("${resolve_source}" "${resolve_staged}" main.lurender.json)
    configure_file("${resolve_source}/resolve.lushader.json.in" "${resolve_staged}/resolve.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_opaque_material_resolve
        MANIFEST "${resolve_staged}/resolve.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_opaque_material_resolve_RUNTIME_PACKAGE PARENT_PATH resolve_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_DIRECTORY="${resolve_package_directory}")
    set(starter_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/secondary_ray_starter")
    ludus_stage_render_graph_inputs("${resolve_source}" "${starter_staged}" main.lurender.json)
    configure_file("${resolve_source}/starter.lushader.json.in" "${starter_staged}/starter.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_secondary_ray_starter
        MANIFEST "${starter_staged}/starter.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_secondary_ray_starter_RUNTIME_PACKAGE PARENT_PATH starter_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_SECONDARY_RAY_STARTER_DIRECTORY="${starter_package_directory}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_rough_pair_slice_fresh
        MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/rough_pair_slice_template/main.lushader.json"
        CONFIGURATION FreshSlice RUNTIME_PACKAGE)
    cmake_path(GET rg2_rough_pair_slice_fresh_RUNTIME_PACKAGE PARENT_PATH rough_pair_fresh_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_ROUGH_PAIR_SLICE_FRESH_DIRECTORY=\"${rough_pair_fresh_directory}\")
    set(guided_fg_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/guided_fg_independent")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/guided_restir_fg_plus" "${guided_fg_staged}")
    file(READ "${guided_fg_staged}/main.lushader.json" guided_fg_manifest)
    string(JSON guided_fg_setting_count LENGTH "${guided_fg_manifest}" settings)
    math(EXPR guided_fg_setting_last "${guided_fg_setting_count} - 1")
    foreach(setting_index RANGE ${guided_fg_setting_last})
        string(JSON setting_id GET "${guided_fg_manifest}" settings ${setting_index} id)
        if(setting_id MATCHES "^IS_FG_(GUIDING|TEMPORAL|SPATIAL)_ENABLED$")
            string(JSON guided_fg_manifest SET "${guided_fg_manifest}" settings ${setting_index} value false)
        endif()
    endforeach()
    file(WRITE "${guided_fg_staged}/main.lushader.json" "${guided_fg_manifest}\n")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_guided_fg_independent
        MANIFEST "${guided_fg_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_guided_fg_independent_RUNTIME_PACKAGE PARENT_PATH guided_fg_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_GUIDED_FG_INDEPENDENT_DIRECTORY=\"${guided_fg_package_directory}\"")
    # Compile the no-reuse graph with each diagnostic output from the production shade callback.
    # Keep the input manifest beside the complete staged shader/configuration closure.
    foreach(guided_fg_component IN ITEMS 1 2 3 4 frozen)
        set(guided_fg_output ${guided_fg_component})
        if(guided_fg_component STREQUAL "frozen")
            set(guided_fg_output 3)
        endif()
        set(guided_fg_component_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/guided_fg_component_${guided_fg_component}")
        ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/guided_restir_fg_plus"
            "${guided_fg_component_staged}")
        set(guided_fg_component_manifest "${guided_fg_manifest}")
        foreach(setting_index RANGE ${guided_fg_setting_last})
            string(JSON setting_id GET "${guided_fg_component_manifest}" settings ${setting_index} id)
            if(setting_id STREQUAL "FG_RADIANCE_COMPONENT")
                string(JSON guided_fg_component_manifest SET "${guided_fg_component_manifest}"
                    settings ${setting_index} value ${guided_fg_output})
            elseif(setting_id STREQUAL "IS_FG_GUIDING_ENABLED" AND guided_fg_component STREQUAL "frozen")
                string(JSON guided_fg_component_manifest SET "${guided_fg_component_manifest}"
                    settings ${setting_index} value true)
            elseif(setting_id STREQUAL "FG_PHOTON_BOUNCES")
                string(JSON guided_fg_component_manifest SET "${guided_fg_component_manifest}"
                    settings ${setting_index} value 2)
            elseif(setting_id STREQUAL "FG_CAMERA_BOUNCES")
                set(guided_fg_camera_bounces 0)
                if(guided_fg_component STREQUAL "4")
                    set(guided_fg_camera_bounces 1)
                endif()
                string(JSON guided_fg_component_manifest SET "${guided_fg_component_manifest}"
                    settings ${setting_index} value ${guided_fg_camera_bounces})
            endif()
        endforeach()
        file(WRITE "${guided_fg_component_staged}/main.lushader.json" "${guided_fg_component_manifest}\n")
        if(guided_fg_component STREQUAL "frozen")
            configure_file(tests/guided_fg_frozen_histogram.luslh
                "${guided_fg_component_staged}/main_shaders/frozen_histogram.luslh" COPYONLY)
            # Override only the staged directional probability. A renamed buffer must not
            # silently turn the frozen CPU/GPU comparison into an adaptive run.
            file(READ "${guided_fg_component_staged}/main_shaders/guiding.lusl" guided_fg_guide_source)
            set(guided_fg_direction_store
                "resources.Pool.Words[address + 1 + cell] = uint32x4(asuint(probability), 0, 0, 0);")
            string(REPLACE "${guided_fg_direction_store}"
                "probability = GetFgFrozenTestProbability(cell);\n            ${guided_fg_direction_store}"
                guided_fg_guide_source "${guided_fg_guide_source}")
            string(REGEX MATCHALL "GetFgFrozenTestProbability[(]cell[)]" guided_fg_overrides "${guided_fg_guide_source}")
            list(LENGTH guided_fg_overrides guided_fg_override_count)
            if(NOT guided_fg_override_count EQUAL 1)
                message(FATAL_ERROR "Expected one frozen Guided FG direction override, found ${guided_fg_override_count}. "
                    "Update guided_fg_direction_store to match the direction write in guiding.lusl.")
            endif()
            file(WRITE "${guided_fg_component_staged}/main_shaders/guiding.lusl"
                "#include \"frozen_histogram.luslh\"\n${guided_fg_guide_source}")
        endif()
        string(TOUPPER "${guided_fg_component}" guided_fg_component_definition)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_guided_fg_component_${guided_fg_component}"
            MANIFEST "${guided_fg_component_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_guided_fg_component_${guided_fg_component}_RUNTIME_PACKAGE" PARENT_PATH guided_fg_component_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_GUIDED_FG_COMPONENT_${guided_fg_component_definition}_DIRECTORY=\"${guided_fg_component_directory}\"")
    endforeach()
    # Run the same production template with separate raw-linear components for CPU/GPU qualification.
    set(omv_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/one_more_vertex_nee_template")
    file(READ "${omv_template_staged}/main.lushader.json" omv_manifest)
    foreach(omv_component RANGE 1 3)
        set(omv_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/one_more_vertex_component_${omv_component}")
        ludus_stage_render_graph_inputs("${omv_template_staged}" "${omv_staged}" main.lushader.json)
        string(JSON omv_component_manifest SET "${omv_manifest}" settings 2 value ${omv_component})
        file(WRITE "${omv_staged}/main.lushader.json" "${omv_component_manifest}\n")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_one_more_vertex_component_${omv_component}"
            MANIFEST "${omv_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_one_more_vertex_component_${omv_component}_RUNTIME_PACKAGE" PARENT_PATH omv_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_ONE_MORE_VERTEX_COMPONENT_${omv_component}_DIRECTORY=\"${omv_package_directory}\"")
    endforeach()
    # The polygonal-light template's frame capture profile: its ray kernels link the template's
    # scene_interface.capture_visibility_queries, which only RenderGraphPackage::DecodeCaptureProfile admits.
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_polygonal_light_sampling_capture
        MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/polygonal_light_sampling_template/main.lushader.json"
        CAPTURE_PROFILE_PACKAGE)
    cmake_path(GET rg2_polygonal_light_sampling_capture_CAPTURE_PROFILE_PACKAGE PARENT_PATH polygonal_capture_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_CAPTURE_DIRECTORY=\"${polygonal_capture_directory}\"")
    set(shared_ray_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/shared_ray")
    set(shared_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/shared_ray")
    ludus_stage_render_graph_fixture("${shared_ray_source}" "${shared_ray_staged}")
    foreach(configuration IN ITEMS Default Native ComputeBvh)
        string(TOLOWER "${configuration}" configuration_suffix)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_shared_ray_${configuration_suffix}
            MANIFEST "${shared_ray_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_shared_ray_${configuration_suffix}_RUNTIME_PACKAGE PARENT_PATH shared_ray_package_directory)
        string(TOUPPER "${configuration}" configuration_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_SHARED_RAY_${configuration_definition}_DIRECTORY=\"${shared_ray_package_directory}\"")
    endforeach()
    # The hair coverage probe uses the same traversal configurations with query-outcome callbacks.
    set(hair_card_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/hair_card_ray")
    ludus_stage_render_graph_fixture("${shared_ray_source}" "${hair_card_ray_staged}" callbacks.slang)
    configure_file(tests/hair_card_visibility.slang "${hair_card_ray_staged}/main_shaders/callbacks.slang" COPYONLY)
    foreach(configuration IN ITEMS Default Native ComputeBvh)
        string(TOLOWER "${configuration}" configuration_suffix)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_hair_card_ray_${configuration_suffix}
            MANIFEST "${hair_card_ray_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_hair_card_ray_${configuration_suffix}_RUNTIME_PACKAGE PARENT_PATH hair_card_ray_directory)
        string(TOUPPER "${configuration}" configuration_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_HAIR_CARD_RAY_${configuration_definition}_DIRECTORY=\"${hair_card_ray_directory}\"")
    endforeach()
    # The traversal parity callbacks written in LUSL against the generated scene declarations.
    set(traversal_parity_lusl_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/traversal_parity_lusl")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/traversal_parity_lusl"
        "${traversal_parity_lusl_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_traversal_parity_lusl
        MANIFEST "${traversal_parity_lusl_staged}/main.lushader.json" CONFIGURATION TriangleLoop RUNTIME_PACKAGE)
    cmake_path(GET rg2_traversal_parity_lusl_RUNTIME_PACKAGE PARENT_PATH traversal_parity_lusl_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_TRAVERSAL_PARITY_LUSL_DIRECTORY=\"${traversal_parity_lusl_directory}\"")
    if(APPLE)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_traversal_parity_lusl_native
            MANIFEST "${traversal_parity_lusl_staged}/main.lushader.json" CONFIGURATION Native RUNTIME_PACKAGE)
        cmake_path(GET rg2_traversal_parity_lusl_native_RUNTIME_PACKAGE PARENT_PATH traversal_parity_lusl_native_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            LUDUS_RG3_TRAVERSAL_PARITY_LUSL_NATIVE_DIRECTORY="${traversal_parity_lusl_native_directory}")
    endif()
    ludus_add_traversal_parity(ludus_render_graph_ray_tests Native)
    # Two typed LUSL query providers bound through one generated entry (issue 3683), and the engine
    # traversals they wrap as controls; the GPU test compares each provider with its control.
    set(query_providers_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/query_providers")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/query_providers"
        "${query_providers_staged}")
    foreach(configuration IN ITEMS TriangleLoop ComputeBvh ProviderDefault ProviderBvh)
        string(TOLOWER "${configuration}" configuration_suffix)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_query_providers_${configuration_suffix}
            MANIFEST "${query_providers_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_query_providers_${configuration_suffix}_RUNTIME_PACKAGE PARENT_PATH query_providers_directory)
        string(TOUPPER "${configuration}" configuration_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_QUERY_PROVIDERS_${configuration_definition}_DIRECTORY=\"${query_providers_directory}\"")
    endforeach()
    # ComputeBvh rays along the edge opposite each triangle's first corner reload their hits.
    set(bvh_edge_barycentrics_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/bvh_edge_barycentrics")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/bvh_edge_barycentrics"
        "${bvh_edge_barycentrics_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_bvh_edge_barycentrics
        MANIFEST "${bvh_edge_barycentrics_staged}/main.lushader.json" CONFIGURATION ComputeBvh RUNTIME_PACKAGE)
    cmake_path(GET rg2_bvh_edge_barycentrics_RUNTIME_PACKAGE PARENT_PATH bvh_edge_barycentrics_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_BVH_EDGE_BARYCENTRICS_DIRECTORY=\"${bvh_edge_barycentrics_directory}\"")
    # The compute ray-tracing template's extra configuration runs without native ray tracing.
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_compute_ray_tracing_bvh_template
        MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/compute_ray_tracing_template/main.lushader.json"
        CONFIGURATION ComputeBvh RUNTIME_PACKAGE)
    cmake_path(GET rg2_compute_ray_tracing_bvh_template_RUNTIME_PACKAGE PARENT_PATH compute_bvh_template_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_TEMPLATE_DIRECTORY=\"${compute_bvh_template_directory}\"")
    # Slang differential oracle of the LUSL compute_ray_tracing template (L5d wave 3): same-device pixel hash parity
    # and in-process A/B GPU timing for both Default (NativeQuery) and ComputeBvh.
    set(compute_slang_oracle_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/compute_ray_tracing_slang_oracle")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/compute_ray_tracing_slang_oracle"
        "${compute_slang_oracle_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_compute_ray_tracing_slang_oracle
        MANIFEST "${compute_slang_oracle_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_compute_ray_tracing_slang_oracle_RUNTIME_PACKAGE PARENT_PATH compute_slang_oracle_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_COMPUTE_RAY_TRACING_SLANG_ORACLE_DIRECTORY=\"${compute_slang_oracle_directory}\"")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_compute_ray_tracing_bvh_slang_oracle
        MANIFEST "${compute_slang_oracle_staged}/main.lushader.json" CONFIGURATION ComputeBvh RUNTIME_PACKAGE)
    cmake_path(GET rg2_compute_ray_tracing_bvh_slang_oracle_RUNTIME_PACKAGE PARENT_PATH compute_bvh_slang_oracle_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_SLANG_ORACLE_DIRECTORY=\"${compute_bvh_slang_oracle_directory}\"")
    # Slang differential oracle of the LUSL simple_compute_ray_tracing template (L5d wave 3).
    set(simple_compute_slang_oracle_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/simple_compute_ray_tracing_slang_oracle")
    ludus_stage_render_graph_fixture(
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/simple_compute_ray_tracing_slang_oracle"
        "${simple_compute_slang_oracle_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_simple_compute_ray_tracing_slang_oracle
        MANIFEST "${simple_compute_slang_oracle_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_simple_compute_ray_tracing_slang_oracle_RUNTIME_PACKAGE PARENT_PATH
        simple_compute_slang_oracle_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_SIMPLE_COMPUTE_RAY_TRACING_SLANG_ORACLE_DIRECTORY=\"${simple_compute_slang_oracle_directory}\"")
    # Slang differential oracles of the LUSL visibility_buffer and opaque_material_resolve templates (L5d wave 3).
    set(visibility_slang_oracle_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/visibility_buffer_slang_oracle")
    ludus_stage_render_graph_fixture(
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/visibility_buffer_slang_oracle"
        "${visibility_slang_oracle_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_visibility_buffer_slang_oracle
        MANIFEST "${visibility_slang_oracle_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_visibility_buffer_slang_oracle_RUNTIME_PACKAGE PARENT_PATH visibility_slang_oracle_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_VISIBILITY_BUFFER_SLANG_ORACLE_DIRECTORY=\"${visibility_slang_oracle_directory}\"")
    set(opaque_resolve_slang_oracle_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/opaque_material_resolve_slang_oracle")
    ludus_stage_render_graph_inputs("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/visibility_buffer_slang_oracle"
        "${opaque_resolve_slang_oracle_staged}" main.lurender.json)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/visibility_buffer_slang_oracle/resolve.lushader.json.in"
        "${opaque_resolve_slang_oracle_staged}/resolve.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_opaque_material_resolve_slang_oracle
        MANIFEST "${opaque_resolve_slang_oracle_staged}/resolve.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_opaque_material_resolve_slang_oracle_RUNTIME_PACKAGE PARENT_PATH
        opaque_resolve_slang_oracle_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_SLANG_ORACLE_DIRECTORY=\"${opaque_resolve_slang_oracle_directory}\"")
    # Slang differential oracles of migrated LUSL render-graph templates (L5d wave 3).
    foreach(oracle_template IN ITEMS light_transformer visibility_secondary_rays hybrid_shadows hybrid_reflections
            hybrid_indirect_diffuse tiled_vbuffer_nee veach_guibas_mis line_sampling salesin_jarosz_lines
            polygonal_light_sampling slice_sampling_luminaire one_more_vertex_nee ris_projected_solid_angle
            rao_blackwell_mh rough_pair_slice wave_tracing steinberg_plt steinberg_physical_optics
            conditional_restir restir_gi guided_restir_fg_plus restir_di)
        set(oracle_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${oracle_template}_slang_oracle")
        ludus_stage_render_graph_fixture(
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/${oracle_template}_slang_oracle"
            "${oracle_staged}")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_${oracle_template}_slang_oracle"
            MANIFEST "${oracle_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_${oracle_template}_slang_oracle_RUNTIME_PACKAGE" PARENT_PATH oracle_directory)
        string(TOUPPER "${oracle_template}" oracle_macro)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_${oracle_macro}_SLANG_ORACLE_DIRECTORY=\"${oracle_directory}\"")
    endforeach()
    set(scene_ray_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_ray")
    set(scene_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/scene_ray")
    ludus_stage_render_graph_fixture("${scene_ray_source}" "${scene_ray_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_ray
        MANIFEST "${scene_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_scene_ray_RUNTIME_PACKAGE PARENT_PATH scene_ray_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_SCENE_RAY_DIRECTORY="${scene_ray_package_directory}")
    function(ludus_stage_ray_invocation_fixture original destination mode)
        # Reuse authored callbacks and change only the invocation on each logical RT node.
        # The rewritten graph is written only when it changes, so reconfiguring does not recook it.
        ludus_stage_render_graph_inputs("${original}" "${destination}" main.lurender.json)
        file(READ "${original}/main.lurender.json" document)
        string(JSON node_count LENGTH "${document}" configurations 0 nodes)
        math(EXPR last_node "${node_count} - 1")
        set(ray_index 0)
        foreach(node_index RANGE 0 ${last_node})
            string(JSON node_kind GET "${document}" configurations 0 nodes ${node_index} kind)
            if(node_kind STREQUAL "RayTracingPipeline")
                if(mode STREQUAL "Native" OR ray_index EQUAL 0)
                    string(JSON document SET "${document}" configurations 0 nodes ${node_index} invocation type "\"RayTracing\"")
                else()
                    string(JSON document SET "${document}" configurations 0 nodes ${node_index} invocation type "\"Compute\"")
                    if(ray_index EQUAL 1)
                        set(traversal NativeQuery)
                    else()
                        set(traversal TriangleLoop)
                    endif()
                    string(JSON document SET "${document}" configurations 0 nodes ${node_index} invocation traversal "\"${traversal}\"")
                endif()
                math(EXPR ray_index "${ray_index} + 1")
            endif()
        endforeach()
        file(WRITE "${destination}.lurender.json" "${document}")
        file(COPY_FILE "${destination}.lurender.json" "${destination}/main.lurender.json" ONLY_IF_DIFFERENT)
    endfunction()
    if(APPLE)
        set(native_visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/native_visibility")
        ludus_stage_ray_invocation_fixture("${visibility_staged}" "${native_visibility_staged}" Native)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_native_visibility
            MANIFEST "${native_visibility_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_native_visibility_RUNTIME_PACKAGE PARENT_PATH native_visibility_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            LUDUS_RG3_NATIVE_VISIBILITY_DIRECTORY="${native_visibility_package_directory}")
        set(native_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/native_ray")
        ludus_stage_ray_invocation_fixture("${scene_ray_staged}" "${native_ray_staged}" Native)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_native_ray
            MANIFEST "${native_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_native_ray_RUNTIME_PACKAGE PARENT_PATH native_ray_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            LUDUS_RG3_NATIVE_RAY_DIRECTORY="${native_ray_package_directory}")
    endif()
    set(ordered_ray_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/ordered_ray")
    set(ordered_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/ordered_ray")
    ludus_stage_render_graph_fixture("${ordered_ray_source}" "${ordered_ray_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_ordered_ray
        MANIFEST "${ordered_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_ordered_ray_RUNTIME_PACKAGE PARENT_PATH ordered_ray_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_ORDERED_RAY_DIRECTORY="${ordered_ray_package_directory}")
    # The same fixture with scene_interface.kernel_linking "PerProgram", so the ordered-ray GPU test checks that one
    # kernel per ray program renders the merged kernel's pixels.
    set(ordered_ray_per_program_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/ordered_ray_per_program")
    ludus_stage_render_graph_inputs("${ordered_ray_staged}" "${ordered_ray_per_program_staged}" main.lushader.json)
    file(READ "${ordered_ray_staged}/main.lushader.json" ordered_ray_manifest)
    string(JSON ordered_ray_technique_count LENGTH "${ordered_ray_manifest}" techniques)
    math(EXPR ordered_ray_technique_last "${ordered_ray_technique_count} - 1")
    set(has_ordered_ray_interface FALSE)
    foreach(technique_index RANGE ${ordered_ray_technique_last})
        string(JSON interface_type ERROR_VARIABLE interface_error
            TYPE "${ordered_ray_manifest}" techniques ${technique_index} scene_interface)
        if(interface_error STREQUAL "NOTFOUND" AND interface_type STREQUAL "OBJECT")
            string(JSON ordered_ray_manifest SET "${ordered_ray_manifest}"
                techniques ${technique_index} scene_interface kernel_linking "\"PerProgram\"")
            set(has_ordered_ray_interface TRUE)
        endif()
    endforeach()
    if(NOT has_ordered_ray_interface)
        message(FATAL_ERROR "${ordered_ray_staged}/main.lushader.json declares no scene_interface.")
    endif()
    # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
    file(WRITE "${ordered_ray_per_program_staged}.lushader.json" "${ordered_ray_manifest}\n")
    file(COPY_FILE "${ordered_ray_per_program_staged}.lushader.json"
        "${ordered_ray_per_program_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_ordered_ray_per_program
        MANIFEST "${ordered_ray_per_program_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_ordered_ray_per_program_RUNTIME_PACKAGE PARENT_PATH ordered_ray_per_program_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_ORDERED_RAY_PER_PROGRAM_DIRECTORY="${ordered_ray_per_program_package_directory}")
    if(APPLE)
        set(mixed_invocation_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/mixed_invocation")
        ludus_stage_ray_invocation_fixture("${ordered_ray_staged}" "${mixed_invocation_staged}" Mixed)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_mixed_invocation
            MANIFEST "${mixed_invocation_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_mixed_invocation_RUNTIME_PACKAGE PARENT_PATH mixed_invocation_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            LUDUS_RG3_MIXED_INVOCATION_DIRECTORY="${mixed_invocation_package_directory}")
    endif()
    set(compute_split_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/compute_split")
    set(compute_split_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/compute_split")
    ludus_stage_render_graph_fixture("${compute_split_source}" "${compute_split_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_compute_split
        MANIFEST "${compute_split_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_compute_split_RUNTIME_PACKAGE PARENT_PATH compute_split_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_COMPUTE_SPLIT_DIRECTORY="${compute_split_package_directory}")
    # Scene compute passes (compute ray-tracing C1/C2): a single compute pass, its raster
    # configuration for renderer selection, and a mixed compute + ray sequence.
    set(scene_compute_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_compute")
    set(scene_compute_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/scene_compute")
    ludus_stage_render_graph_fixture("${scene_compute_source}" "${scene_compute_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_compute
        MANIFEST "${scene_compute_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_scene_compute_RUNTIME_PACKAGE PARENT_PATH scene_compute_package_directory)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_compute_raster
        MANIFEST "${scene_compute_staged}/main.lushader.json" CONFIGURATION Raster RUNTIME_PACKAGE)
    cmake_path(GET rg2_scene_compute_raster_RUNTIME_PACKAGE PARENT_PATH scene_compute_raster_package_directory)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_work_items
        MANIFEST "${scene_compute_staged}/main.lushader.json" CONFIGURATION WorkItems RUNTIME_PACKAGE)
    cmake_path(GET rg2_scene_work_items_RUNTIME_PACKAGE PARENT_PATH scene_work_items_package_directory)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_color_input
        MANIFEST "${scene_compute_staged}/main.lushader.json" CONFIGURATION ColorInput RUNTIME_PACKAGE)
    cmake_path(GET rg2_scene_color_input_RUNTIME_PACKAGE PARENT_PATH scene_color_input_package_directory)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_named_color_inputs
        MANIFEST "${scene_compute_staged}/main.lushader.json" CONFIGURATION NamedColorInputs RUNTIME_PACKAGE)
    cmake_path(GET rg2_scene_named_color_inputs_RUNTIME_PACKAGE PARENT_PATH scene_named_color_inputs_package_directory)
    # Native ray queries in a merged Metal kernel: paths with several closest and visibility queries per invocation.
    set(native_multi_query_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/native_multi_query")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/native_multi_query"
        "${native_multi_query_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_native_multi_query
        MANIFEST "${native_multi_query_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_native_multi_query_RUNTIME_PACKAGE PARENT_PATH native_multi_query_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_NATIVE_MULTI_QUERY_DIRECTORY="${native_multi_query_package_directory}")
    # GetEmitterBounds: a compute pass compares the packed emitter bounds with their triangles.
    set(emitter_bounds_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/emitter_bounds")
    set(emitter_bounds_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/emitter_bounds")
    ludus_stage_render_graph_fixture("${emitter_bounds_source}" "${emitter_bounds_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_emitter_bounds
        MANIFEST "${emitter_bounds_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_emitter_bounds_RUNTIME_PACKAGE PARENT_PATH emitter_bounds_package_directory)
    # scene_interface.polygonal_light_sampling: a compute pass reads the renderer-bound LTC table at slot 13.
    set(ltc_table_fixture_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/ltc_table")
    set(ltc_table_fixture_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/ltc_table")
    ludus_stage_render_graph_fixture("${ltc_table_fixture_source}" "${ltc_table_fixture_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_ltc_table
        MANIFEST "${ltc_table_fixture_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_ltc_table_RUNTIME_PACKAGE PARENT_PATH ltc_table_fixture_package_directory)
    # The test recomputes the kernel's lookup cases from the same header.
    target_include_directories(ludus_render_graph_ray_tests PRIVATE "${ltc_table_fixture_source}/main_shaders")
    set(compute_mixed_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/compute_mixed")
    set(compute_mixed_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/compute_mixed")
    ludus_stage_render_graph_fixture("${compute_mixed_source}" "${compute_mixed_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_compute_mixed
        MANIFEST "${compute_mixed_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_compute_mixed_RUNTIME_PACKAGE PARENT_PATH compute_mixed_package_directory)
    ludus_add_native_edge_table_fixture(ludus_render_graph_ray_tests)
    # Single-pass RayTracingPipeline reference for the compute-ray-tracing template (C4).
    set(direct_lighting_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/direct_lighting_reference")
    set(direct_lighting_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/direct_lighting_reference")
    ludus_stage_render_graph_fixture("${direct_lighting_source}" "${direct_lighting_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_direct_lighting_reference
        MANIFEST "${direct_lighting_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_direct_lighting_reference_RUNTIME_PACKAGE PARENT_PATH direct_lighting_package_directory)
    # Single-pass RayTracingPipeline references for the Veach and Guibas MIS template, one per shade
    # pass: the MIS estimator and each strategy alone (REFERENCE_STRATEGY 0, 1 and 2).
    set(veach_guibas_reference_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/veach_guibas_reference")
    foreach(veach_guibas_variant IN ITEMS "mis;0" "light_sampling;1" "bsdf_sampling;2")
        list(GET veach_guibas_variant 0 veach_guibas_name)
        list(GET veach_guibas_variant 1 LUDUS_VEACH_GUIBAS_REFERENCE_STRATEGY)
        set(veach_guibas_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/veach_guibas_reference_${veach_guibas_name}")
        ludus_stage_render_graph_fixture("${veach_guibas_reference_source}" "${veach_guibas_staged}")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests
            NAME "rg2_veach_guibas_reference_${veach_guibas_name}"
            MANIFEST "${veach_guibas_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_veach_guibas_reference_${veach_guibas_name}_RUNTIME_PACKAGE" PARENT_PATH
            veach_guibas_package_directory)
        string(TOUPPER "${veach_guibas_name}" veach_guibas_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_VEACH_GUIBAS_REFERENCE_${veach_guibas_definition}_DIRECTORY=\"${veach_guibas_package_directory}\"")
    endforeach()
    # The Veach and Guibas template once per other MIS_HEURISTIC value (the staged default is power):
    # the same sources with only that Graph setting's value replaced.
    set(veach_guibas_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/veach_guibas_mis_template")
    # Stage the same project edits that an SDK author makes: add a provider and change the binding.
    set(veach_cosine_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/veach_guibas_mis_cosine")
    ludus_stage_render_graph_inputs("${veach_guibas_template_staged}" "${veach_cosine_staged}"
        continuation_proposal.slang)
    configure_file("${veach_guibas_reference_source}/cosine_hemisphere_proposal.slang"
        "${veach_cosine_staged}/main_shaders/cosine_hemisphere_proposal.slang" COPYONLY)
    file(READ "${veach_guibas_template_staged}/main_shaders/continuation_proposal.slang" veach_continuation_binding)
    string(REPLACE "typealias ContinuationProposal = StandardBsdfContinuationProposal;"
        "#include \"cosine_hemisphere_proposal.slang\"\ntypealias ContinuationProposal = CosineHemisphereProposal;"
        veach_cosine_binding "${veach_continuation_binding}")
    if(veach_cosine_binding STREQUAL veach_continuation_binding)
        message(FATAL_ERROR "The Veach and Guibas template is missing its default continuation binding.")
    endif()
    file(CONFIGURE OUTPUT "${veach_cosine_staged}/main_shaders/continuation_proposal.slang"
        CONTENT "${veach_cosine_binding}" @ONLY)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_veach_guibas_mis_cosine
        MANIFEST "${veach_cosine_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_veach_guibas_mis_cosine_RUNTIME_PACKAGE PARENT_PATH veach_cosine_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_VEACH_GUIBAS_MIS_COSINE_DIRECTORY="${veach_cosine_package_directory}")

    file(READ "${veach_guibas_template_staged}/main.lushader.json" veach_guibas_manifest)
    string(JSON veach_guibas_setting_count LENGTH "${veach_guibas_manifest}" settings)
    set(mis_heuristic_index -1)
    math(EXPR veach_guibas_setting_last "${veach_guibas_setting_count} - 1")
    foreach(setting_index RANGE ${veach_guibas_setting_last})
        string(JSON setting_id GET "${veach_guibas_manifest}" settings ${setting_index} id)
        if(setting_id STREQUAL "MIS_HEURISTIC")
            set(mis_heuristic_index ${setting_index})
        endif()
    endforeach()
    if(mis_heuristic_index LESS 0)
        message(FATAL_ERROR "The Veach and Guibas MIS template manifest has no MIS_HEURISTIC setting.")
    endif()
    foreach(mis_variant IN ITEMS "balance;0" "cutoff;2" "maximum;3")
        list(GET mis_variant 0 mis_name)
        list(GET mis_variant 1 mis_value)
        set(mis_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/veach_guibas_mis_${mis_name}")
        ludus_stage_render_graph_inputs("${veach_guibas_template_staged}" "${mis_staged}" main.lushader.json)
        string(JSON mis_manifest SET "${veach_guibas_manifest}" settings ${mis_heuristic_index} value ${mis_value})
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${mis_staged}.lushader.json" "${mis_manifest}\n")
        file(COPY_FILE "${mis_staged}.lushader.json" "${mis_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_veach_guibas_mis_${mis_name}"
            MANIFEST "${mis_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_veach_guibas_mis_${mis_name}_RUNTIME_PACKAGE" PARENT_PATH mis_package_directory)
        string(TOUPPER "${mis_name}" mis_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_VEACH_GUIBAS_MIS_${mis_definition}_DIRECTORY=\"${mis_package_directory}\"")
    endforeach()
    # The steinberg-plt template with Graph settings replaced, each variant a name followed by setting/value
    # pairs: 20 mm and 200 mm natural point sources, whose spectra the tests compare, and a flat grating with the
    # 20 mm source, whose wave and geometric images must agree. Sources of a few millimetres make sub-pixel glints
    # at the tests' 96 x 64 resolution.
    set(plt_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/steinberg_plt_template")
    file(READ "${plt_template_staged}/main.lushader.json" plt_manifest)
    string(JSON plt_setting_count LENGTH "${plt_manifest}" settings)
    math(EXPR plt_setting_last "${plt_setting_count} - 1")
    foreach(plt_variant IN ITEMS "small_source;PLT_POINT_SOURCE_RADIUS_MILLIMETERS;20"
            "large_source;PLT_POINT_SOURCE_RADIUS_MILLIMETERS;200"
            "flat;PLT_POINT_SOURCE_RADIUS_MILLIMETERS;20;PLT_GRATING_AMPLITUDE_NANOMETERS;0")
        list(POP_FRONT plt_variant plt_name)
        set(plt_variant_manifest "${plt_manifest}")
        while(plt_variant)
            list(POP_FRONT plt_variant plt_setting plt_value)
            set(plt_setting_index -1)
            foreach(setting_index RANGE ${plt_setting_last})
                string(JSON setting_id GET "${plt_manifest}" settings ${setting_index} id)
                if(setting_id STREQUAL plt_setting)
                    set(plt_setting_index ${setting_index})
                endif()
            endforeach()
            if(plt_setting_index LESS 0)
                message(FATAL_ERROR "The steinberg-plt template manifest has no ${plt_setting} setting.")
            endif()
            string(JSON plt_variant_manifest SET "${plt_variant_manifest}" settings ${plt_setting_index} value
                ${plt_value})
        endwhile()
        set(plt_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/steinberg_plt_${plt_name}")
        ludus_stage_render_graph_inputs("${plt_template_staged}" "${plt_staged}" main.lushader.json)
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${plt_staged}.lushader.json" "${plt_variant_manifest}\n")
        file(COPY_FILE "${plt_staged}.lushader.json" "${plt_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_steinberg_plt_${plt_name}"
            MANIFEST "${plt_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_steinberg_plt_${plt_name}_RUNTIME_PACKAGE" PARENT_PATH plt_package_directory)
        string(TOUPPER "${plt_name}" plt_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_STEINBERG_PLT_${plt_definition}_DIRECTORY=\"${plt_package_directory}\"")
    endforeach()
    # The steinberg-physical-optics template with Graph settings replaced, in the same name/setting/value form: a
    # radiator a thousand times smaller than the paper's 1 mm^2, whose more coherent light a grating disperses, and a
    # camera polarizer at 0 and 90 degrees, whose two images add up to the unpolarized one.
    set(physical_optics_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/steinberg_physical_optics_template")
    file(READ "${physical_optics_template_staged}/main.lushader.json" physical_optics_manifest)
    string(JSON physical_optics_setting_count LENGTH "${physical_optics_manifest}" settings)
    math(EXPR physical_optics_setting_last "${physical_optics_setting_count} - 1")
    foreach(physical_optics_variant IN ITEMS "coherent;PO_RADIATOR_AREA_SQUARE_MILLIMETERS;0.001"
            "polarizer_horizontal;PO_CAMERA_POLARIZER;true;PO_CAMERA_POLARIZER_ANGLE_DEGREES;0"
            "polarizer_vertical;PO_CAMERA_POLARIZER;true;PO_CAMERA_POLARIZER_ANGLE_DEGREES;90")
        list(POP_FRONT physical_optics_variant physical_optics_name)
        set(physical_optics_variant_manifest "${physical_optics_manifest}")
        while(physical_optics_variant)
            list(POP_FRONT physical_optics_variant physical_optics_setting physical_optics_value)
            set(physical_optics_setting_index -1)
            foreach(setting_index RANGE ${physical_optics_setting_last})
                string(JSON setting_id GET "${physical_optics_manifest}" settings ${setting_index} id)
                if(setting_id STREQUAL physical_optics_setting)
                    set(physical_optics_setting_index ${setting_index})
                endif()
            endforeach()
            if(physical_optics_setting_index LESS 0)
                message(FATAL_ERROR
                    "The steinberg-physical-optics template manifest has no ${physical_optics_setting} setting.")
            endif()
            string(JSON physical_optics_variant_manifest SET "${physical_optics_variant_manifest}" settings
                ${physical_optics_setting_index} value ${physical_optics_value})
        endwhile()
        set(physical_optics_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/steinberg_physical_optics_${physical_optics_name}")
        ludus_stage_render_graph_inputs("${physical_optics_template_staged}" "${physical_optics_staged}" main.lushader.json)
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${physical_optics_staged}.lushader.json" "${physical_optics_variant_manifest}\n")
        file(COPY_FILE "${physical_optics_staged}.lushader.json" "${physical_optics_staged}/main.lushader.json"
            ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests
            NAME "rg2_steinberg_physical_optics_${physical_optics_name}"
            MANIFEST "${physical_optics_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_steinberg_physical_optics_${physical_optics_name}_RUNTIME_PACKAGE" PARENT_PATH
            physical_optics_package_directory)
        string(TOUPPER "${physical_optics_name}" physical_optics_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_${physical_optics_definition}_DIRECTORY=\"${physical_optics_package_directory}\"")
    endforeach()
    # The restir-gi template with Graph settings replaced, in the same name/setting/value form: without temporal and
    # spatial reuse every pixel keeps only its own initial sample, the plain Monte Carlo estimator that unbiased reuse
    # must agree with; and the biased variant, which normalizes by every merged M without visibility rays.
    set(restir_gi_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/restir_gi_template")
    file(READ "${restir_gi_template_staged}/main.lushader.json" restir_gi_manifest)
    string(JSON restir_gi_setting_count LENGTH "${restir_gi_manifest}" settings)
    math(EXPR restir_gi_setting_last "${restir_gi_setting_count} - 1")
    foreach(restir_gi_variant IN ITEMS "no_reuse;IS_RESTIR_GI_TEMPORAL_ENABLED;false;IS_RESTIR_GI_SPATIAL_ENABLED;false"
            "biased;IS_RESTIR_GI_UNBIASED;false"
            "production_max_bounces;RESTIR_GI_PATH_BOUNCES;2;RESTIR_GI_SOURCE_DISTRIBUTION;1;IS_RESTIR_GI_TARGET_SCATTERED;true"
            "pairwise_max_draws;RESTIR_GI_PATH_BOUNCES;2;RESTIR_GI_SOURCE_DISTRIBUTION;1;IS_RESTIR_GI_TARGET_SCATTERED;true;RESTIR_PAIRWISE_SAMPLES;8;RESTIR_PAIRWISE_CANONICAL_SAMPLES;8")
        list(POP_FRONT restir_gi_variant restir_gi_name)
        set(restir_gi_variant_manifest "${restir_gi_manifest}")
        while(restir_gi_variant)
            list(POP_FRONT restir_gi_variant restir_gi_setting restir_gi_value)
            set(restir_gi_setting_index -1)
            foreach(setting_index RANGE ${restir_gi_setting_last})
                string(JSON setting_id GET "${restir_gi_manifest}" settings ${setting_index} id)
                if(setting_id STREQUAL restir_gi_setting)
                    set(restir_gi_setting_index ${setting_index})
                endif()
            endforeach()
            if(restir_gi_setting_index LESS 0)
                message(FATAL_ERROR "The restir-gi template manifest has no ${restir_gi_setting} setting.")
            endif()
            string(JSON restir_gi_variant_manifest SET "${restir_gi_variant_manifest}" settings
                ${restir_gi_setting_index} value ${restir_gi_value})
        endwhile()
        set(restir_gi_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/restir_gi_${restir_gi_name}")
        ludus_stage_render_graph_inputs("${restir_gi_template_staged}" "${restir_gi_staged}" main.lushader.json)
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${restir_gi_staged}.lushader.json" "${restir_gi_variant_manifest}\n")
        file(COPY_FILE "${restir_gi_staged}.lushader.json" "${restir_gi_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
        set(restir_gi_configuration Default)
        if(restir_gi_name STREQUAL "production_max_bounces")
            set(restir_gi_configuration Production)
        elseif(restir_gi_name STREQUAL "pairwise_max_draws")
            set(restir_gi_configuration StochasticPairwise)
        endif()
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_restir_gi_${restir_gi_name}"
            MANIFEST "${restir_gi_staged}/main.lushader.json" CONFIGURATION "${restir_gi_configuration}" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_restir_gi_${restir_gi_name}_RUNTIME_PACKAGE" PARENT_PATH restir_gi_package_directory)
        string(TOUPPER "${restir_gi_name}" restir_gi_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_RESTIR_GI_${restir_gi_definition}_DIRECTORY=\"${restir_gi_package_directory}\"")
    endforeach()
    # Conditional suffix transport: independent baselines, legacy endpoints and maximum path length.
    set(conditional_restir_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/conditional_restir_template")
    file(READ "${conditional_restir_template_staged}/main.lushader.json" conditional_restir_manifest)
    string(JSON conditional_restir_setting_count LENGTH "${conditional_restir_manifest}" settings)
    math(EXPR conditional_restir_setting_last "${conditional_restir_setting_count} - 1")
    foreach(conditional_restir_variant IN ITEMS "no_reuse;IS_CRIS_TEMPORAL_ENABLED;false;IS_CRIS_SPATIAL_ENABLED;false"
            "direct;CRIS_PREFIX_BOUNCES;0;CRIS_SUFFIX_BOUNCES;0"
            "endpoints;CRIS_SUFFIX_BOUNCES;0"
            "immediate;CRIS_PREFIX_BOUNCES;0;IS_CRIS_TEMPORAL_ENABLED;false;IS_CRIS_SPATIAL_ENABLED;false"
            "maximum;CRIS_SUFFIX_BOUNCES;7;IS_CRIS_TEMPORAL_ENABLED;false;IS_CRIS_SPATIAL_ENABLED;false")
        list(POP_FRONT conditional_restir_variant conditional_restir_name)
        set(conditional_restir_variant_manifest "${conditional_restir_manifest}")
        while(conditional_restir_variant)
            list(POP_FRONT conditional_restir_variant conditional_restir_setting conditional_restir_value)
            set(conditional_restir_setting_index -1)
            foreach(setting_index RANGE ${conditional_restir_setting_last})
                string(JSON setting_id GET "${conditional_restir_manifest}" settings ${setting_index} id)
                if(setting_id STREQUAL conditional_restir_setting)
                    set(conditional_restir_setting_index ${setting_index})
                endif()
            endforeach()
            if(conditional_restir_setting_index LESS 0)
                message(FATAL_ERROR "The conditional-restir template manifest has no ${conditional_restir_setting} setting.")
            endif()
            string(JSON conditional_restir_variant_manifest SET "${conditional_restir_variant_manifest}" settings
                ${conditional_restir_setting_index} value ${conditional_restir_value})
        endwhile()
        set(conditional_restir_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/conditional_restir_${conditional_restir_name}")
        ludus_stage_render_graph_inputs("${conditional_restir_template_staged}" "${conditional_restir_staged}" main.lushader.json)
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${conditional_restir_staged}.lushader.json" "${conditional_restir_variant_manifest}\n")
        file(COPY_FILE "${conditional_restir_staged}.lushader.json" "${conditional_restir_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_conditional_restir_${conditional_restir_name}"
            MANIFEST "${conditional_restir_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_conditional_restir_${conditional_restir_name}_RUNTIME_PACKAGE" PARENT_PATH conditional_restir_package_directory)
        string(TOUPPER "${conditional_restir_name}" conditional_restir_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_CONDITIONAL_RESTIR_${conditional_restir_definition}_DIRECTORY=\"${conditional_restir_package_directory}\"")
    endforeach()
    # The Veach and Guibas template with every scene compute pass on the triangle loop, so the
    # line-sampling comparison with its lightSampling output needs no native ray profile.
    set(veach_guibas_loop_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/veach_guibas_mis_triangle_loop")
    ludus_stage_render_graph_inputs("${veach_guibas_template_staged}" "${veach_guibas_loop_staged}" library.lurender.json)
    file(READ "${veach_guibas_template_staged}/library.lurender.json" veach_guibas_library)
    string(JSON veach_guibas_node_count LENGTH "${veach_guibas_library}" configurations 0 nodes)
    math(EXPR veach_guibas_node_last "${veach_guibas_node_count} - 1")
    foreach(node_index RANGE ${veach_guibas_node_last})
        string(JSON node_kind GET "${veach_guibas_library}" configurations 0 nodes ${node_index} kind)
        if(node_kind STREQUAL "ComputePipeline")
            string(JSON veach_guibas_library SET "${veach_guibas_library}"
                configurations 0 nodes ${node_index} invocation traversal "\"TriangleLoop\"")
        endif()
    endforeach()
    file(WRITE "${veach_guibas_loop_staged}.lurender.json" "${veach_guibas_library}\n")
    file(COPY_FILE "${veach_guibas_loop_staged}.lurender.json" "${veach_guibas_loop_staged}/library.lurender.json"
        ONLY_IF_DIFFERENT)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_veach_guibas_mis_triangle_loop
        MANIFEST "${veach_guibas_loop_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_veach_guibas_mis_triangle_loop_RUNTIME_PACKAGE PARENT_PATH veach_guibas_loop_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_VEACH_GUIBAS_MIS_TRIANGLE_LOOP_DIRECTORY="${veach_guibas_loop_package_directory}")
    # The opt-in [.ris-projected-solid-angle-benchmark] packages: the ris-projected-solid-angle and Veach and Guibas
    # templates with every scene compute pass on the compute BVH, so both trace with one traversal, and with the
    # BSDF-only program replaced by tests/render_graph_query_count.luslh, which runs the unchanged MIS program and
    # returns its query counts. The MIS and light-only programs are the templates' own.
    foreach(benchmark_template IN ITEMS ris_projected_solid_angle veach_guibas_mis)
        set(benchmark_source "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${benchmark_template}_template")
        set(benchmark_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${benchmark_template}_benchmark")
        ludus_stage_render_graph_inputs("${benchmark_source}" "${benchmark_staged}"
            main.lushader.json library.lurender.json shade.lusl)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/render_graph_query_count.luslh"
            "${benchmark_staged}/main_shaders/query_count.luslh" COPYONLY)
        file(READ "${benchmark_source}/main_shaders/shade.lusl" benchmark_shade)
        # The whole module is type-checked. The replaced BSDF callback is no longer a manifest entry,
        # so its unused body must accept the replacement callback's view of the same hits port.
        string(REPLACE "ShadeBsdfSamplingResources" "CountMultipleImportanceQueriesResources"
            benchmark_shade "${benchmark_shade}")
        file(WRITE "${benchmark_staged}.shade.lusl" "${benchmark_shade}\n#include \"query_count.luslh\"\n")
        file(COPY_FILE "${benchmark_staged}.shade.lusl" "${benchmark_staged}/main_shaders/shade.lusl"
            ONLY_IF_DIFFERENT)
        file(READ "${benchmark_source}/main.lushader.json" benchmark_manifest)
        string(JSON benchmark_program_count LENGTH "${benchmark_manifest}" programs)
        math(EXPR benchmark_program_last "${benchmark_program_count} - 1")
        set(benchmark_program_found OFF)
        foreach(program_index RANGE ${benchmark_program_last})
            string(JSON program_id GET "${benchmark_manifest}" programs ${program_index} id)
            if(program_id STREQUAL "ShadeBsdfSampling")
                string(JSON benchmark_manifest SET "${benchmark_manifest}"
                    programs ${program_index} source "\"main_shaders/shade.lusl\"")
                string(JSON benchmark_manifest SET "${benchmark_manifest}"
                    programs ${program_index} function "\"CountMultipleImportanceQueries\"")
                # The callback signature lives in the test include, outside entry-file signature discovery.
                string(JSON benchmark_manifest SET "${benchmark_manifest}"
                    programs ${program_index} graph_resources true)
                set(benchmark_program_found ON)
            endif()
        endforeach()
        if(NOT benchmark_program_found)
            message(FATAL_ERROR "The ${benchmark_template} template manifest has no ShadeBsdfSampling program.")
        endif()
        file(READ "${benchmark_source}/library.lurender.json" benchmark_library)
        string(JSON benchmark_node_count LENGTH "${benchmark_library}" configurations 0 nodes)
        math(EXPR benchmark_node_last "${benchmark_node_count} - 1")
        foreach(node_index RANGE ${benchmark_node_last})
            string(JSON node_kind GET "${benchmark_library}" configurations 0 nodes ${node_index} kind)
            if(node_kind STREQUAL "ComputePipeline")
                string(JSON benchmark_library SET "${benchmark_library}"
                    configurations 0 nodes ${node_index} invocation traversal "\"ComputeBvh\"")
            endif()
        endforeach()
        if(NOT benchmark_template STREQUAL "ris_projected_solid_angle")
            # Rewrite the staged files only when they change, so reconfiguring does not rebuild the package.
            file(WRITE "${benchmark_staged}.lushader.json" "${benchmark_manifest}\n")
            file(COPY_FILE "${benchmark_staged}.lushader.json" "${benchmark_staged}/main.lushader.json"
                ONLY_IF_DIFFERENT)
            file(WRITE "${benchmark_staged}.lurender.json" "${benchmark_library}\n")
            file(COPY_FILE "${benchmark_staged}.lurender.json" "${benchmark_staged}/library.lurender.json"
                ONLY_IF_DIFFERENT)
            ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_${benchmark_template}_benchmark"
                MANIFEST "${benchmark_staged}/main.lushader.json" RUNTIME_PACKAGE)
            cmake_path(GET "rg2_${benchmark_template}_benchmark_RUNTIME_PACKAGE" PARENT_PATH
                benchmark_package_directory)
            string(TOUPPER "${benchmark_template}" benchmark_definition)
            target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
                "LUDUS_RG3_${benchmark_definition}_BENCHMARK_DIRECTORY=\"${benchmark_package_directory}\"")
            set(power_staged "${benchmark_staged}_mesh_power")
            ludus_stage_render_graph_inputs("${benchmark_staged}" "${power_staged}" main.lushader.json)
            string(JSON selector_setting GET "${benchmark_manifest}" settings 3 id)
            if(NOT selector_setting STREQUAL "IS_MESH_POWER_SELECTION_ENABLED")
                message(FATAL_ERROR "Veach and Guibas benchmark could not find the mesh power setting.")
            endif()
            string(JSON power_manifest SET "${benchmark_manifest}" settings 3 value true)
            file(WRITE "${power_staged}.lushader.json" "${power_manifest}\n")
            file(COPY_FILE "${power_staged}.lushader.json" "${power_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
            ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_veach_guibas_mis_mesh_power
                MANIFEST "${power_staged}/main.lushader.json" RUNTIME_PACKAGE)
            cmake_path(GET rg2_veach_guibas_mis_mesh_power_RUNTIME_PACKAGE PARENT_PATH power_package_directory)
            target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
                LUDUS_RG3_VEACH_GUIBAS_MESH_POWER_DIRECTORY="${power_package_directory}")
            continue()
        endif()
        # One RIS package per RIS_TARGET:RIS_CANDIDATE_COUNT:RIS_NORMALIZATION_CANDIDATE_COUNT variant; the benchmark
        # measures each against the same Veach and Guibas reference. The first variants are the template's exact
        # target and its defaults; a longer list measures an M and K sweep without rebuilding the others.
        set(LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS "0:32:8;1:8:4" CACHE STRING
            "RIS_TARGET:RIS_CANDIDATE_COUNT:RIS_NORMALIZATION_CANDIDATE_COUNT variants of the opt-in RIS benchmark")
        foreach(setting_id IN ITEMS RIS_TARGET RIS_CANDIDATE_COUNT RIS_NORMALIZATION_CANDIDATE_COUNT)
            set(benchmark_${setting_id}_index -1)
        endforeach()
        string(JSON benchmark_setting_count LENGTH "${benchmark_manifest}" settings)
        math(EXPR benchmark_setting_last "${benchmark_setting_count} - 1")
        foreach(setting_index RANGE ${benchmark_setting_last})
            string(JSON setting_id GET "${benchmark_manifest}" settings ${setting_index} id)
            set(benchmark_${setting_id}_index ${setting_index})
        endforeach()
        set(benchmark_variant_entries "")
        set(benchmark_variant_count 0)
        foreach(benchmark_variant IN LISTS LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS)
            string(REPLACE ":" ";" benchmark_variant_values "${benchmark_variant}")
            list(LENGTH benchmark_variant_values benchmark_variant_length)
            if(NOT benchmark_variant_length EQUAL 3)
                message(FATAL_ERROR "RIS benchmark variant '${benchmark_variant}' is not TARGET:M:K.")
            endif()
            list(GET benchmark_variant_values 0 variant_target)
            list(GET benchmark_variant_values 1 variant_candidates)
            list(GET benchmark_variant_values 2 variant_normalization)
            set(variant_manifest "${benchmark_manifest}")
            foreach(setting_pair IN ITEMS "RIS_TARGET;${variant_target}" "RIS_CANDIDATE_COUNT;${variant_candidates}"
                    "RIS_NORMALIZATION_CANDIDATE_COUNT;${variant_normalization}")
                list(GET setting_pair 0 setting_id)
                list(GET setting_pair 1 setting_value)
                if(benchmark_${setting_id}_index LESS 0)
                    message(FATAL_ERROR "The ris_projected_solid_angle template manifest has no ${setting_id} setting.")
                endif()
                string(JSON variant_manifest SET "${variant_manifest}"
                    settings ${benchmark_${setting_id}_index} value ${setting_value})
            endforeach()
            set(variant_suffix "t${variant_target}_m${variant_candidates}_k${variant_normalization}")
            set(variant_staged "${benchmark_staged}_${variant_suffix}")
            ludus_stage_render_graph_inputs("${benchmark_source}" "${variant_staged}"
                main.lushader.json library.lurender.json shade.lusl)
            configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/render_graph_query_count.luslh"
                "${variant_staged}/main_shaders/query_count.luslh" COPYONLY)
            file(COPY_FILE "${benchmark_staged}.shade.lusl" "${variant_staged}/main_shaders/shade.lusl"
                ONLY_IF_DIFFERENT)
            # Rewrite the staged files only when they change, so reconfiguring does not rebuild the package.
            file(WRITE "${variant_staged}.lushader.json" "${variant_manifest}\n")
            file(COPY_FILE "${variant_staged}.lushader.json" "${variant_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
            file(WRITE "${variant_staged}.lurender.json" "${benchmark_library}\n")
            file(COPY_FILE "${variant_staged}.lurender.json" "${variant_staged}/library.lurender.json"
                ONLY_IF_DIFFERENT)
            set(variant_name "rg2_ris_projected_solid_angle_benchmark_${variant_suffix}")
            ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "${variant_name}"
                MANIFEST "${variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
            cmake_path(GET "${variant_name}_RUNTIME_PACKAGE" PARENT_PATH variant_package_directory)
            string(APPEND benchmark_variant_entries
                "    {{\"${variant_package_directory}\", \"${variant_name}.lurgrt\"}, "
                "${variant_target}, ${variant_candidates}, ${variant_normalization}}, \\\n")
            math(EXPR benchmark_variant_count "${benchmark_variant_count} + 1")
        endforeach()
        if(benchmark_variant_count EQUAL 0)
            message(FATAL_ERROR "LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS lists no variant.")
        endif()
        set(benchmark_variant_header "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/ris_projected_solid_angle_benchmark_variants")
        file(WRITE "${benchmark_variant_header}/variants.h.staged"
            "// Generated from LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS by modules/graphics/renderer.\n"
            "#define LUDUS_RG3_RIS_BENCHMARK_VARIANT_COUNT ${benchmark_variant_count}\n"
            "#define LUDUS_RG3_RIS_BENCHMARK_VARIANTS \\\n${benchmark_variant_entries}\n")
        file(COPY_FILE "${benchmark_variant_header}/variants.h.staged"
            "${benchmark_variant_header}/ris_projected_solid_angle_benchmark_variants.h" ONLY_IF_DIFFERENT)
        target_include_directories(ludus_render_graph_ray_tests PRIVATE "${benchmark_variant_header}")
    endforeach()
    # The salesin-jarosz-lines template with its POINT_LINE_MIS_HEURISTIC Graph setting set to power (the staged
    # default is balance), and the point_line_densities kernel over the template's own strategy and
    # weight sources under each heuristic (point-line PL2).
    set(point_line_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/salesin_jarosz_lines_template")
    file(READ "${point_line_template_staged}/main.lushader.json" point_line_manifest)
    string(JSON point_line_setting_count LENGTH "${point_line_manifest}" settings)
    set(point_line_heuristic_index -1)
    math(EXPR point_line_setting_last "${point_line_setting_count} - 1")
    foreach(setting_index RANGE ${point_line_setting_last})
        string(JSON setting_id GET "${point_line_manifest}" settings ${setting_index} id)
        if(setting_id STREQUAL "POINT_LINE_MIS_HEURISTIC")
            set(point_line_heuristic_index ${setting_index})
        endif()
    endforeach()
    if(point_line_heuristic_index LESS 0)
        message(FATAL_ERROR "The salesin-jarosz-lines template manifest has no POINT_LINE_MIS_HEURISTIC setting.")
    endif()
    set(point_line_power_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/salesin_jarosz_lines_power")
    file(COPY "${point_line_template_staged}/" DESTINATION "${point_line_power_staged}"
        PATTERN "main.lushader.json" EXCLUDE)
    string(JSON point_line_power_manifest SET "${point_line_manifest}" settings ${point_line_heuristic_index} value 1)
    # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
    file(WRITE "${point_line_power_staged}.lushader.json" "${point_line_power_manifest}\n")
    file(COPY_FILE "${point_line_power_staged}.lushader.json" "${point_line_power_staged}/main.lushader.json"
        ONLY_IF_DIFFERENT)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_salesin_jarosz_lines_power
        MANIFEST "${point_line_power_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_salesin_jarosz_lines_power_RUNTIME_PACKAGE PARENT_PATH point_line_power_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_SALESIN_JAROSZ_LINES_POWER_DIRECTORY="${point_line_power_package_directory}")
    # The polygonal-light-sampling template with PROJECTED_SOLID_ANGLE_MIS_VISIBILITY set to 1, so its color output is
    # Peters' weighted balance heuristic (2021, section 4.2), for the occluded-penumbra comparison with v = 1/2.
    set(polygonal_light_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/polygonal_light_sampling_template")
    file(READ "${polygonal_light_template_staged}/main.lushader.json" polygonal_light_manifest)
    string(JSON polygonal_light_setting_count LENGTH "${polygonal_light_manifest}" settings)
    set(polygonal_light_visibility_index -1)
    math(EXPR polygonal_light_setting_last "${polygonal_light_setting_count} - 1")
    foreach(setting_index RANGE ${polygonal_light_setting_last})
        string(JSON setting_id GET "${polygonal_light_manifest}" settings ${setting_index} id)
        if(setting_id STREQUAL "PROJECTED_SOLID_ANGLE_MIS_VISIBILITY")
            set(polygonal_light_visibility_index ${setting_index})
        endif()
    endforeach()
    if(polygonal_light_visibility_index LESS 0)
        message(FATAL_ERROR
            "The polygonal-light-sampling template manifest has no PROJECTED_SOLID_ANGLE_MIS_VISIBILITY setting.")
    endif()
    set(polygonal_light_weighted_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/polygonal_light_sampling_weighted")
    file(COPY "${polygonal_light_template_staged}/" DESTINATION "${polygonal_light_weighted_staged}"
        PATTERN "main.lushader.json" EXCLUDE)
    string(JSON polygonal_light_weighted_manifest SET "${polygonal_light_manifest}"
        settings ${polygonal_light_visibility_index} value 1)
    # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
    file(WRITE "${polygonal_light_weighted_staged}.lushader.json" "${polygonal_light_weighted_manifest}\n")
    file(COPY_FILE "${polygonal_light_weighted_staged}.lushader.json"
        "${polygonal_light_weighted_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_polygonal_light_sampling_weighted
        MANIFEST "${polygonal_light_weighted_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_polygonal_light_sampling_weighted_RUNTIME_PACKAGE PARENT_PATH
        polygonal_light_weighted_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_WEIGHTED_DIRECTORY="${polygonal_light_weighted_package_directory}")
    set(point_line_densities_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/point_line_densities")
    set(point_line_densities_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/point_line_densities")
    file(COPY "${point_line_densities_source}/" DESTINATION "${point_line_densities_staged}" PATTERN "*.in" EXCLUDE)
    foreach(point_line_source IN ITEMS line_sampling.slang multiple_importance.slang)
        file(COPY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/salesin_jarosz_lines_slang_oracle/main_shaders/${point_line_source}"
            "${point_line_densities_staged}/main_shaders/${point_line_source}" ONLY_IF_DIFFERENT)
    endforeach()
    configure_file("${point_line_densities_source}/main.lushader.json.in"
        "${point_line_densities_staged}/balance.lushader.json" @ONLY)
    file(READ "${point_line_densities_staged}/balance.lushader.json" point_line_densities_manifest)
    string(JSON point_line_densities_heuristic GET "${point_line_densities_manifest}" settings 0 id)
    if(NOT point_line_densities_heuristic STREQUAL "POINT_LINE_MIS_HEURISTIC")
        message(FATAL_ERROR "The point_line_densities manifest must list POINT_LINE_MIS_HEURISTIC first.")
    endif()
    foreach(point_line_variant IN ITEMS "balance;0" "power;1")
        list(GET point_line_variant 0 point_line_name)
        list(GET point_line_variant 1 point_line_value)
        string(JSON point_line_variant_manifest SET "${point_line_densities_manifest}"
            settings 0 value ${point_line_value})
        set(point_line_variant_staged "${point_line_densities_staged}_${point_line_name}")
        file(COPY "${point_line_densities_staged}/" DESTINATION "${point_line_variant_staged}"
            PATTERN "*.lushader.json" EXCLUDE)
        file(WRITE "${point_line_variant_staged}.lushader.json" "${point_line_variant_manifest}\n")
        file(COPY_FILE "${point_line_variant_staged}.lushader.json" "${point_line_variant_staged}/main.lushader.json"
            ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_point_line_densities_${point_line_name}"
            MANIFEST "${point_line_variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_point_line_densities_${point_line_name}_RUNTIME_PACKAGE" PARENT_PATH
            point_line_densities_package_directory)
        string(TOUPPER "${point_line_name}" point_line_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_POINT_LINE_DENSITIES_${point_line_definition}_DIRECTORY=\"${point_line_densities_package_directory}\"")
    endforeach()
    # FindVisibleLineIntervals against analytic intervals (point-line PL1), once with a TriangleLoop
    # pass and once with a NativeQuery pass, which must give the same software line traversal.
    set(line_visibility_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/line_visibility")
    set(line_visibility_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/line_visibility")
    ludus_stage_render_graph_fixture("${line_visibility_source}" "${line_visibility_staged}")
    foreach(configuration IN ITEMS Loop Native)
        string(TOLOWER "${configuration}" configuration_suffix)
        string(TOUPPER "${configuration}" configuration_definition)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_line_visibility_${configuration_suffix}
            MANIFEST "${line_visibility_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_line_visibility_${configuration_suffix}_RUNTIME_PACKAGE PARENT_PATH
            line_visibility_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_LINE_VISIBILITY_${configuration_definition}_DIRECTORY=\"${line_visibility_package_directory}\"")
    endforeach()
    # Scene query v2 (issue 3682): raw CPU/GPU record parity, once per traversal strategy, which the v2 triangle
    # provider ignores. The fixture's case table is shared with render_graph_scene_query_tests.cpp.
    set(scene_query_v2_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/scene_query_v2")
    set(scene_query_v2_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/scene_query_v2")
    ludus_stage_render_graph_fixture("${scene_query_v2_source}" "${scene_query_v2_staged}")
    foreach(configuration IN ITEMS Bvh Loop Native)
        string(TOLOWER "${configuration}" configuration_suffix)
        string(TOUPPER "${configuration}" configuration_definition)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_scene_query_v2_${configuration_suffix}
            MANIFEST "${scene_query_v2_staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
        cmake_path(GET rg2_scene_query_v2_${configuration_suffix}_RUNTIME_PACKAGE PARENT_PATH
            scene_query_v2_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_SCENE_QUERY_V2_${configuration_definition}_DIRECTORY=\"${scene_query_v2_package_directory}\"")
    endforeach()
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/work_item_records.cpp
        tests/render_graph_scene_query_tests.cpp)
    target_include_directories(ludus_render_graph_ray_tests PRIVATE "${scene_query_v2_source}/main_shaders")
    # Environment importance sampling (issue 3278): SampleLight draws and densities against the CPU distribution. The CPU
    # kernel test runs the same package (build_cpu_ray_kernels.py).
    set(environment_sampling_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/environment_sampling")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/environment_sampling"
        "${environment_sampling_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_environment_sampling
        MANIFEST "${environment_sampling_staged}/main.lushader.json" CONFIGURATION Bvh RUNTIME_PACKAGE)
    cmake_path(GET rg2_environment_sampling_RUNTIME_PACKAGE PARENT_PATH environment_sampling_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_ENVIRONMENT_SAMPLING_DIRECTORY=\"${environment_sampling_package_directory}\"")
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_environment_sampling_tests.cpp)
    # Mixed mesh, sphere and plane scene (issue 3684): one integrator source cooked once per scene_query_providers list.
    # Triangles declares no analytic provider, so its graph must reject the scene.
    set(mixed_query_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/mixed_query")
    set(mixed_query_providers_Bvh "[\"TriangleBvh\", \"Analytic\"]")
    set(mixed_query_providers_Scan "[\"TriangleScan\", \"Analytic\"]")
    set(mixed_query_providers_Reordered "[\"Analytic\", \"TriangleBvh\"]")
    set(mixed_query_providers_Voxel "[\"TriangleBvh\", \"Analytic\", \"Voxel\"]")
    set(mixed_query_providers_Field "[\"TriangleBvh\", \"Analytic\", \"Field\"]")
    set(mixed_query_providers_Triangles "[\"TriangleBvh\"]")
    set(mixed_query_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/mixed_query")
    ludus_stage_render_graph_fixture("${mixed_query_source}" "${mixed_query_staged}")
    foreach(variant IN ITEMS Bvh Scan Reordered Triangles Voxel Field)
        string(TOLOWER "${variant}" variant_suffix)
        string(TOUPPER "${variant}" variant_definition)
        set(variant_staged "${mixed_query_staged}_${variant_suffix}")
        ludus_stage_render_graph_inputs("${mixed_query_staged}" "${variant_staged}" main.lushader.json)
        file(READ "${mixed_query_staged}/main.lushader.json" manifest)
        string(JSON technique_count LENGTH "${manifest}" techniques)
        math(EXPR technique_last "${technique_count} - 1")
        string(JSON manifest SET "${manifest}" techniques ${technique_last} scene_interface scene_query_providers
            "${mixed_query_providers_${variant}}")
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${variant_staged}.lushader.json" "${manifest}\n")
        file(COPY_FILE "${variant_staged}.lushader.json" "${variant_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_mixed_query_${variant_suffix}
            MANIFEST "${variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_mixed_query_${variant_suffix}_RUNTIME_PACKAGE PARENT_PATH mixed_query_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_MIXED_QUERY_${variant_definition}_DIRECTORY=\"${mixed_query_package_directory}\"")
    endforeach()
    include(tests/mixed_query_collections.cmake)
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_mixed_query_tests.cpp)
    # The Virtual detector template (issue 3689) against its CPU reference.
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_virtual_detector_tests.cpp)
    # Planar mask and detector frame queries (issue 4166) in a graph that does not use the field estimator.
    set(planar_mask_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/planar_mask")
    ludus_stage_render_graph_fixture("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/planar_mask" "${planar_mask_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_planar_mask
        MANIFEST "${planar_mask_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_planar_mask_RUNTIME_PACKAGE PARENT_PATH planar_mask_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_PLANAR_MASK_DIRECTORY=\"${planar_mask_package_directory}\"")
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_planar_mask_tests.cpp)
    # Shared primary interactions between hybrid visibility and ray-only path tracing (issue 3687).
    set(shared_primary_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/shared_primary")
    set(shared_primary_ray_only_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/shared_primary_ray_only")
    ludus_stage_render_graph_inputs("${shared_primary_source}/main_shaders"
        "${shared_primary_ray_only_staged}/main_shaders")
    file(COPY_FILE "${shared_primary_source}/ray_only.lurender.json"
        "${shared_primary_ray_only_staged}/main.lurender.json" ONLY_IF_DIFFERENT)
    configure_file("${shared_primary_source}/ray_only.lushader.json.in"
        "${shared_primary_ray_only_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_shared_primary_ray_only
        MANIFEST "${shared_primary_ray_only_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_shared_primary_ray_only_RUNTIME_PACKAGE PARENT_PATH shared_primary_ray_only_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_SHARED_PRIMARY_RAY_ONLY_DIRECTORY=\"${shared_primary_ray_only_directory}\"")
    set(shared_primary_hybrid_base "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/shared_primary_hybrid")
    ludus_stage_render_graph_inputs("${shared_primary_source}/main_shaders"
        "${shared_primary_hybrid_base}/main_shaders")
    file(COPY_FILE "${shared_primary_source}/hybrid.lurender.json"
        "${shared_primary_hybrid_base}/main.lurender.json" ONLY_IF_DIFFERENT)
    configure_file("${shared_primary_source}/hybrid.lushader.json.in"
        "${shared_primary_hybrid_base}/main.lushader.json" @ONLY)
    set(shared_primary_providers_Bvh "[\"TriangleBvh\", \"Analytic\", \"Field\"]")
    set(shared_primary_providers_Scan "[\"TriangleScan\", \"Analytic\"]")
    set(shared_primary_providers_Reordered "[\"Analytic\", \"TriangleBvh\"]")
    foreach(variant IN ITEMS Bvh Scan Reordered)
        string(TOLOWER "${variant}" variant_suffix)
        string(TOUPPER "${variant}" variant_definition)
        set(variant_staged "${shared_primary_hybrid_base}_${variant_suffix}")
        ludus_stage_render_graph_inputs("${shared_primary_hybrid_base}" "${variant_staged}" main.lushader.json)
        file(READ "${shared_primary_hybrid_base}/main.lushader.json" manifest)
        string(JSON technique_count LENGTH "${manifest}" techniques)
        math(EXPR technique_last "${technique_count} - 1")
        string(JSON manifest SET "${manifest}" techniques ${technique_last} scene_interface scene_query_providers
            "${shared_primary_providers_${variant}}")
        file(WRITE "${variant_staged}.lushader.json" "${manifest}\n")
        file(COPY_FILE "${variant_staged}.lushader.json" "${variant_staged}/main.lushader.json" ONLY_IF_DIFFERENT)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_shared_primary_hybrid_${variant_suffix}
            MANIFEST "${variant_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET rg2_shared_primary_hybrid_${variant_suffix}_RUNTIME_PACKAGE PARENT_PATH shared_primary_hybrid_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_SHARED_PRIMARY_HYBRID_${variant_definition}_DIRECTORY=\"${shared_primary_hybrid_directory}\"")
    endforeach()
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_shared_primary_tests.cpp)
    target_include_directories(ludus_render_graph_ray_tests PRIVATE "${shared_primary_source}/main_shaders")
    # Checked edge construction (issue 3941): raw MakeEdgeHit records against the CPU twin. The function spends no ray
    # query, so the compute BVH and native configurations bind the same packed hierarchy.
    ludus_add_edge_parity_fixture(ludus_render_graph_ray_tests edge_hit Bvh Native Records)
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_edge_hit_tests.cpp)
    # Edge visibility (issue 3942): both legs of a diffraction path against the CPU twin and an independent trace, once
    # per traversal strategy, by position in Slang and by name in LUSL.
    ludus_add_edge_parity_fixture(ludus_render_graph_ray_tests edge_visibility Bvh Loop Native Records RecordsLoop)
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_edge_visibility_tests.cpp)
    # Single-slit visibility fix and both UTD legs (issue 3943).
    ludus_add_single_slit_visibility_fixture(ludus_render_graph_ray_tests Bvh Loop Native)
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_single_slit_visibility_tests.cpp)
    # The structured-record configurations that Direct3D 12 and WebGPU cook too (issue 3960).
    target_sources(ludus_render_graph_ray_tests PRIVATE tests/render_graph_edge_record_tests.cpp)
    # The point-line PL3 parity oracle: a staged graph cooked again with scene_interface.line_traversal
    # "TriangleLoop", so the GPU tests compare the default BVH line walk with the linear scan.
    function(ludus_stage_line_scan_variant staged destination)
        ludus_stage_render_graph_inputs("${staged}" "${destination}" main.lushader.json)
        file(READ "${staged}/main.lushader.json" manifest)
        string(JSON technique_count LENGTH "${manifest}" techniques)
        math(EXPR technique_last "${technique_count} - 1")
        set(has_scene_interface FALSE)
        foreach(technique_index RANGE ${technique_last})
            string(JSON interface_type ERROR_VARIABLE interface_error
                TYPE "${manifest}" techniques ${technique_index} scene_interface)
            if(interface_error STREQUAL "NOTFOUND" AND interface_type STREQUAL "OBJECT")
                string(JSON manifest SET "${manifest}"
                    techniques ${technique_index} scene_interface line_traversal "\"TriangleLoop\"")
                set(has_scene_interface TRUE)
            endif()
        endforeach()
        if(NOT has_scene_interface)
            message(FATAL_ERROR "${staged}/main.lushader.json declares no scene_interface.")
        endif()
        # Rewrite the staged manifest only when it changes, so reconfiguring does not rebuild the package.
        file(WRITE "${destination}.lushader.json" "${manifest}\n")
        file(COPY_FILE "${destination}.lushader.json" "${destination}/main.lushader.json" ONLY_IF_DIFFERENT)
    endfunction()
    set(line_visibility_scan_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/line_visibility_line_scan")
    ludus_stage_line_scan_variant("${line_visibility_staged}" "${line_visibility_scan_staged}")
    foreach(configuration IN ITEMS Loop Native)
        string(TOLOWER "${configuration}" configuration_suffix)
        string(TOUPPER "${configuration}" configuration_definition)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests
            NAME rg2_line_visibility_${configuration_suffix}_line_scan
            MANIFEST "${line_visibility_scan_staged}/main.lushader.json" CONFIGURATION "${configuration}"
            RUNTIME_PACKAGE)
        cmake_path(GET rg2_line_visibility_${configuration_suffix}_line_scan_RUNTIME_PACKAGE PARENT_PATH
            line_visibility_scan_package_directory)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_LINE_VISIBILITY_${configuration_definition}_LINE_SCAN_DIRECTORY=\"${line_visibility_scan_package_directory}\"")
    endforeach()
    foreach(template_directory IN ITEMS line_sampling salesin_jarosz_lines)
        set(template_scan_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${template_directory}_line_scan")
        ludus_stage_line_scan_variant("${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${template_directory}_template"
            "${template_scan_staged}")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_${template_directory}_line_scan"
            MANIFEST "${template_scan_staged}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_${template_directory}_line_scan_RUNTIME_PACKAGE" PARENT_PATH template_scan_package_directory)
        string(TOUPPER "${template_directory}" template_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_${template_definition}_LINE_SCAN_DIRECTORY=\"${template_scan_package_directory}\"")
    endforeach()
    # Both line templates with every pass on ComputeBvh rays, for the hidden large-scene measurements: a
    # triangle-loop primary or shadow ray would dominate there. Line sampling is also cooked with the
    # line scan for the line query measurement (point-line PL3); point-and-line MIS is compared with
    # point sampling at equal GPU time (the large-scene measurement after PL3).
    foreach(bvh_template IN ITEMS line_sampling salesin_jarosz_lines)
        set(bvh_template_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${bvh_template}_compute_bvh")
        ludus_stage_render_graph_inputs("${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${bvh_template}_template"
            "${bvh_template_staged}" library.lurender.json)
        file(READ "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/${bvh_template}_template/library.lurender.json"
            bvh_template_library)
        string(JSON bvh_template_node_count LENGTH "${bvh_template_library}" configurations 0 nodes)
        math(EXPR bvh_template_node_last "${bvh_template_node_count} - 1")
        foreach(node_index RANGE ${bvh_template_node_last})
            string(JSON node_kind GET "${bvh_template_library}" configurations 0 nodes ${node_index} kind)
            if(node_kind STREQUAL "ComputePipeline")
                string(JSON bvh_template_library SET "${bvh_template_library}"
                    configurations 0 nodes ${node_index} invocation traversal "\"ComputeBvh\"")
            endif()
        endforeach()
        file(WRITE "${bvh_template_staged}.lurender.json" "${bvh_template_library}\n")
        file(COPY_FILE "${bvh_template_staged}.lurender.json" "${bvh_template_staged}/library.lurender.json"
            ONLY_IF_DIFFERENT)
    endforeach()
    set(line_sampling_bvh_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/line_sampling_compute_bvh")
    set(line_sampling_bvh_scan_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/line_sampling_compute_bvh_line_scan")
    ludus_stage_line_scan_variant("${line_sampling_bvh_staged}" "${line_sampling_bvh_scan_staged}")
    foreach(bvh_variant IN ITEMS "line_sampling_compute_bvh;${line_sampling_bvh_staged}"
            "line_sampling_compute_bvh_line_scan;${line_sampling_bvh_scan_staged}"
            "salesin_jarosz_lines_compute_bvh;${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/salesin_jarosz_lines_compute_bvh")
        list(GET bvh_variant 0 bvh_variant_name)
        list(GET bvh_variant 1 bvh_variant_directory)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_${bvh_variant_name}"
            MANIFEST "${bvh_variant_directory}/main.lushader.json" RUNTIME_PACKAGE)
        cmake_path(GET "rg2_${bvh_variant_name}_RUNTIME_PACKAGE" PARENT_PATH bvh_variant_package_directory)
        string(TOUPPER "${bvh_variant_name}" bvh_variant_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_${bvh_variant_definition}_DIRECTORY=\"${bvh_variant_package_directory}\"")
    endforeach()
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_SCENE_COMPUTE_DIRECTORY="${scene_compute_package_directory}"
        LUDUS_RG3_SCENE_COMPUTE_RASTER_DIRECTORY="${scene_compute_raster_package_directory}"
        LUDUS_RG3_SCENE_WORK_ITEMS_DIRECTORY="${scene_work_items_package_directory}"
        LUDUS_RG3_SCENE_COLOR_INPUT_DIRECTORY="${scene_color_input_package_directory}"
        LUDUS_RG3_SCENE_NAMED_COLOR_INPUTS_DIRECTORY="${scene_named_color_inputs_package_directory}"
        LUDUS_RG3_EMITTER_BOUNDS_DIRECTORY="${emitter_bounds_package_directory}"
        LUDUS_RG3_LTC_TABLE_DIRECTORY="${ltc_table_fixture_package_directory}"
        LUDUS_RG3_COMPUTE_MIXED_DIRECTORY="${compute_mixed_package_directory}"
        LUDUS_RG3_DIRECT_LIGHTING_REFERENCE_DIRECTORY="${direct_lighting_package_directory}")
    set(visibility_sequence_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/visibility_sequence")
    set(visibility_sequence_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/visibility_sequence")
    ludus_stage_render_graph_fixture("${visibility_sequence_source}" "${visibility_sequence_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_visibility_sequence
        MANIFEST "${visibility_sequence_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_visibility_sequence_RUNTIME_PACKAGE PARENT_PATH visibility_sequence_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_VISIBILITY_SEQUENCE_DIRECTORY="${visibility_sequence_package_directory}")
    set(restir_source "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/restir_di")
    set(restir_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/restir_di")
    ludus_stage_render_graph_fixture("${restir_source}" "${restir_staged}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_restir_di
        MANIFEST "${restir_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_restir_di_RUNTIME_PACKAGE PARENT_PATH restir_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_RESTIR_DIRECTORY="${restir_package_directory}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_restir_pairwise
        MANIFEST "${restir_staged}/main.lushader.json" CONFIGURATION StochasticPairwise RUNTIME_PACKAGE)
    cmake_path(GET rg2_restir_pairwise_RUNTIME_PACKAGE PARENT_PATH pairwise_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_RESTIR_PAIRWISE_DIRECTORY="${pairwise_package_directory}")
    foreach(restir_kind IN ITEMS di gi)
        if(restir_kind STREQUAL "di")
            set(production_staged "${restir_staged}")
        else()
            set(production_staged "${restir_gi_template_staged}")
        endif()
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME "rg2_restir_${restir_kind}_production"
            MANIFEST "${production_staged}/main.lushader.json" CONFIGURATION Production RUNTIME_PACKAGE)
        set(production_package "rg2_restir_${restir_kind}_production_RUNTIME_PACKAGE")
        cmake_path(GET ${production_package} PARENT_PATH production_directory)
        string(TOUPPER "${restir_kind}" production_definition)
        target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
            "LUDUS_RG3_RESTIR_${production_definition}_PRODUCTION_DIRECTORY=\"${production_directory}\"")
    endforeach()
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_restir_gi_pairwise
        MANIFEST "${restir_gi_template_staged}/main.lushader.json" CONFIGURATION StochasticPairwise RUNTIME_PACKAGE)
    cmake_path(GET rg2_restir_gi_pairwise_RUNTIME_PACKAGE PARENT_PATH pairwise_gi_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_RESTIR_GI_PAIRWISE_DIRECTORY="${pairwise_gi_directory}")
    set(storage_ray_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/storage_ray")
    set(storage_ray_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/storage_ray")
    ludus_stage_render_graph_inputs("${scene_ray_source}" "${storage_ray_staged}" main.lurender.json)
    configure_file("${storage_ray_source}/main.lurender.json" "${storage_ray_staged}/main.lurender.json" COPYONLY)
    configure_file("${storage_ray_source}/reservoir.slang" "${storage_ray_staged}/main_shaders/reservoir.slang" COPYONLY)
    configure_file("${storage_ray_source}/main.lushader.json.in" "${storage_ray_staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME rg2_storage_ray
        MANIFEST "${storage_ray_staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET rg2_storage_ray_RUNTIME_PACKAGE PARENT_PATH storage_ray_package_directory)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        LUDUS_RG3_STORAGE_RAY_DIRECTORY="${storage_ray_package_directory}")
    # Capture/lifecycle cases also prepare private ray graphs. Discover them separately:
    # a cold capture cannot share one short deadline with every preceding lifecycle case.
    catch_discover_tests(ludus_render_graph_ray_tests TEST_SPEC "~[template]"
        TEST_PREFIX "ludus_render_graph_ray: " TEST_LIST LUDUS_RENDER_GRAPH_RAY_CASES
        EXTRA_ARGS --durations yes PROPERTIES TIMEOUT ${renderer_test_case_timeout_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
    # Template acceptance renders thousands of compute-BVH frames, including on
    # software adapters. Discover each case with its own deadline (600 s, or 900 s with sanitizers);
    # newly added templates receive the same isolation without editing a tag exclusion list.
    catch_discover_tests(ludus_render_graph_ray_tests TEST_SPEC "[template]"
        TEST_PREFIX "ludus_render_graph_template: " TEST_LIST LUDUS_RENDER_GRAPH_TEMPLATE_CASES
        EXTRA_ARGS --durations yes PROPERTIES TIMEOUT ${renderer_test_template_timeout_seconds} SKIP_RETURN_CODE 4 DISCOVERY_MODE PRE_TEST)
    set(render_graph_template_labels_file "${CMAKE_CURRENT_BINARY_DIR}/render_graph_template_labels.cmake")
    file(WRITE "${render_graph_template_labels_file}"
        "if(LUDUS_RENDER_GRAPH_RAY_CASES)\n"
        "    set_tests_properties(\${LUDUS_RENDER_GRAPH_RAY_CASES} PROPERTIES LABELS \"renderer;gpu;ray\")\n"
        "endif()\n"
        "if(LUDUS_RENDER_GRAPH_TEMPLATE_CASES)\n"
        "    set_tests_properties(\${LUDUS_RENDER_GRAPH_TEMPLATE_CASES} PROPERTIES LABELS \"renderer;gpu;ray\")\n"
        "endif()\n")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${render_graph_template_labels_file}")
    add_executable(ludus_graph_workgroup_tests tests/graph_workgroup_tests.cpp)
    target_link_libraries(ludus_graph_workgroup_tests PRIVATE ludus_renderer_test_oracles Ludus::GraphicsRenderer
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_graph_workgroup_tests)
    ludus_enable_test_exceptions(ludus_graph_workgroup_tests)
    ludus_compile_renderer_shaders(TARGET ludus_graph_workgroup_tests SHADERS renderer_composite)
    foreach(graph IN ITEMS compute_ray_tracing veach_guibas_mis)
        foreach(shape IN ITEMS linear tiled)
            set(source "${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/${graph}")
            set(staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/workgroups_${graph}_${shape}")
            ludus_stage_render_graph_fixture("${source}" "${staged}" library.lurender.json)
            file(READ "${source}/library.lurender.json" library)
            if(shape STREQUAL tiled)
                string(REPLACE "\"state\": {}" "\"state\": {\"group_size\": [8, 8, 1]}" library "${library}")
            else()
                string(REPLACE "\"state\": {}" "\"state\": {\"group_size\": [64, 1, 1]}" library "${library}")
            endif()
            file(WRITE "${staged}.library.json" "${library}")
            file(COPY_FILE "${staged}.library.json" "${staged}/library.lurender.json" ONLY_IF_DIFFERENT)
            ludus_compile_render_graph(TARGET ludus_graph_workgroup_tests NAME "workgroups_${graph}_${shape}"
                MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
            target_compile_definitions(ludus_graph_workgroup_tests PRIVATE
                LUDUS_WORKGROUP_${graph}_${shape}="${workgroups_${graph}_${shape}_RUNTIME_PACKAGE}")
        endforeach()
    endforeach()
    add_test(NAME ludus_graph_workgroup_pixels COMMAND ludus_graph_workgroup_tests)
    # Both cases skip without native ray queries (lavapipe); Catch2 then returns 4, reported as
    # Skipped like ludus_render_graph_ray_path_capture below.
    set_tests_properties(ludus_graph_workgroup_pixels PROPERTIES
        LABELS "renderer;gpu;ray" TIMEOUT 120 SKIP_RETURN_CODE 4)
    # Ray path capture: each node form's diagnostic LUDUS_RAY_PATH_CAPTURE variant is compiled
    # from the same staged snapshot as its plain header, which the bit-identity checks compare.
    add_executable(ludus_render_graph_ray_path_tests tests/render_graph_ray_path_tests.cpp)
    target_link_libraries(ludus_render_graph_ray_path_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationThreading
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_render_graph_ray_path_tests)
    ludus_enable_test_exceptions(ludus_render_graph_ray_path_tests)
    ludus_compile_renderer_shaders(TARGET ludus_render_graph_ray_path_tests SHADERS renderer_composite)
    set(ray_path_source "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/ray_path")
    set(ray_path_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/ray_path")
    ludus_stage_render_graph_fixture("${ray_path_source}" "${ray_path_staged}")
    set(raytracing_staged "${ray_staged}")
    foreach(ray_path_form IN ITEMS raytracing scene_ray visibility ordered_ray ray_path)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_path_tests NAME rg2_${ray_path_form}_plain
            MANIFEST "${${ray_path_form}_staged}/main.lushader.json")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_path_tests NAME rg2_${ray_path_form}_capture
            MANIFEST "${${ray_path_form}_staged}/main.lushader.json" RAY_PATH_CAPTURE)
    endforeach()
    # The scene compute fixture's software traversal configurations capture without native rays.
    foreach(configuration IN ITEMS TriangleLoop ComputeBvh)
        string(TOLOWER "${configuration}" configuration_suffix)
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_path_tests
            NAME rg2_ray_path_${configuration_suffix}_plain
            MANIFEST "${ray_path_staged}/main.lushader.json" CONFIGURATION "${configuration}")
        ludus_compile_render_graph(TARGET ludus_render_graph_ray_path_tests
            NAME rg2_ray_path_${configuration_suffix}_capture
            MANIFEST "${ray_path_staged}/main.lushader.json" CONFIGURATION "${configuration}" RAY_PATH_CAPTURE)
    endforeach()
    # Waits use the renderer's cold GPU budget: the software adapter compiles pipelines on first use.
    target_compile_definitions(ludus_render_graph_ray_path_tests PRIVATE
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    # The estimator cases render two more software-traversal graphs. They run as their own test so that their
    # cold first frames do not share the capture cases' deadline: on the Linux ASan build the capture cases
    # took 21.8 s and the estimator cases more than 65 s (run 50411349087).
    add_test(NAME ludus_render_graph_ray_path_capture COMMAND ludus_render_graph_ray_path_tests "~[estimator]")
    add_test(NAME ludus_render_graph_ray_path_estimators COMMAND ludus_render_graph_ray_path_tests "[estimator]")
    # Native-query cases skip on a device without hardware ray queries; the software
    # traversal cases still run there. Catch2 3.4 returns 4 only when every case skipped.
    # Thanks to Catch2, Session::runInternal (v3.4.0 src/catch2/catch_session.cpp), and
    # CMake 3.29 SKIP_RETURN_CODE for reporting that as Skipped rather than Failed:
    # https://cmake.org/cmake/help/v3.29/prop_test/SKIP_RETURN_CODE.html
    # The capture cases later took 17.4, 22.5 and 45.4 s there (run 52745120222).
    set_tests_properties(ludus_render_graph_ray_path_capture PROPERTIES
        LABELS "renderer;gpu;ray" TIMEOUT 120 SKIP_RETURN_CODE 4)
    set_tests_properties(ludus_render_graph_ray_path_estimators PROPERTIES
        LABELS "renderer;gpu;ray" TIMEOUT "${renderer_test_case_timeout_seconds}" SKIP_RETURN_CODE 4)
endif()

if(LUDUS_BUILD_TESTS)
    add_executable(ludus_surface_points_tests tests/surface_points_tests.cpp)
    target_link_libraries(ludus_surface_points_tests PRIVATE Ludus::GraphicsRenderer Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_surface_points_tests)
    ludus_enable_test_exceptions(ludus_surface_points_tests)
    add_test(NAME ludus_surface_points_tests COMMAND ludus_surface_points_tests)
    set_tests_properties(ludus_surface_points_tests PROPERTIES LABELS "unit;renderer;build-contract")
endif()
if(TARGET ludus_rhi_render_tests)
    # RS3 result readback on a physical or software adapter: copy bytes, latency and pending polls.
    add_executable(ludus_result_readback_render_tests tests/result_readback_render_tests.cpp)
    target_link_libraries(ludus_result_readback_render_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationContainers
        Ludus::FoundationMath Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_result_readback_render_tests)
    ludus_enable_test_exceptions(ludus_result_readback_render_tests)
    add_test(NAME ludus_result_readback_render_tests COMMAND ludus_result_readback_render_tests)
    set_tests_properties(ludus_result_readback_render_tests PROPERTIES LABELS "renderer;gpu" TIMEOUT 120
        SKIP_REGULAR_EXPRESSION [=[\[capability-unavailable:portable-raster\]]=])
endif()
if(TARGET ludus_rhi_render_tests)
    add_executable(ludus_point_neighbors_render_tests tests/point_neighbors_render_tests.cpp)
    target_link_libraries(ludus_point_neighbors_render_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_point_neighbors_render_tests)
    ludus_enable_test_exceptions(ludus_point_neighbors_render_tests)
    ludus_compile_renderer_shaders(TARGET ludus_point_neighbors_render_tests SHADERS renderer_point_neighbors)
    ludus_compile_renderer_slang_baselines(ludus_point_neighbors_render_tests renderer_point_neighbors)
    if(APPLE)
        target_compile_definitions(ludus_point_neighbors_render_tests PRIVATE LUDUS_TEST_METAL=1)
    endif()
    add_test(NAME ludus_point_neighbors_render_tests COMMAND ludus_point_neighbors_render_tests)
    set_tests_properties(ludus_point_neighbors_render_tests PROPERTIES LABELS "renderer;gpu;compute")
    # Skeletal animation A5 (#1181): skinned lighting, shadows and motion vectors against CPU-posed geometry.
    add_executable(ludus_skinning_render_tests tests/skinning_render_tests.cpp)
    target_include_directories(ludus_skinning_render_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(ludus_skinning_render_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationThreading
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_skinning_render_tests)
    ludus_enable_test_exceptions(ludus_skinning_render_tests)
    ludus_add_software_vulkan_thread_stack(ludus_skinning_render_tests)
    ludus_compile_renderer_shaders(TARGET ludus_skinning_render_tests SHADERS renderer_flat renderer_composite
        renderer_output renderer_shadow renderer_clustered_authored renderer_clustered_authored_shadow
        renderer_clustered_authored_depth renderer_clustered_authored_skinned
        renderer_clustered_authored_skinned_shadow renderer_clustered_authored_skinned_depth renderer_lit_skinned
        renderer_lit_skinned_shadow renderer_motion renderer_motion_skinned renderer_motion_computed renderer_compute_skinning)
    ludus_compile_shader(TARGET ludus_skinning_render_tests NAME motion_probe
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/motion_probe.lusl" VERTEX VertexMain FRAGMENT FragmentMain RASTER)
    add_test(NAME ludus_skinning_render_tests COMMAND ludus_skinning_render_tests)
    set_tests_properties(ludus_skinning_render_tests PROPERTIES LABELS "renderer;gpu" TIMEOUT 300
        SKIP_REGULAR_EXPRESSION [=[\[capability-unavailable:(portable-raster|vertex-storage-buffers)\]]=])
    # Foliage F3 (#1697): World wind deformation, pass agreement, calm fallback and lit ribbon normals.
    add_executable(ludus_foliage_wind_render_tests tests/foliage_wind_render_tests.cpp)
    target_link_libraries(ludus_foliage_wind_render_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationThreading
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_foliage_wind_render_tests)
    ludus_enable_test_exceptions(ludus_foliage_wind_render_tests)
    ludus_add_software_vulkan_thread_stack(ludus_foliage_wind_render_tests)
    ludus_compile_renderer_shaders(TARGET ludus_foliage_wind_render_tests SHADERS renderer_flat renderer_composite
        renderer_output renderer_shadow renderer_material renderer_material_foliage_wind
        renderer_clustered_authored renderer_clustered_authored_shadow renderer_clustered_authored_depth
        renderer_clustered_authored_foliage_wind renderer_clustered_authored_foliage_wind_shadow
        renderer_clustered_authored_foliage_wind_depth)
    add_test(NAME ludus_foliage_wind_render_tests COMMAND ludus_foliage_wind_render_tests)
    set_tests_properties(ludus_foliage_wind_render_tests PROPERTIES LABELS "renderer;gpu" TIMEOUT 300
        SKIP_REGULAR_EXPRESSION [=[\[capability-unavailable:(portable-raster|vertex-storage-buffers)\]]=])
    # Voxel V3 (#3787): Bare vs Chebyshev vs Directional empty-space bound parity and GPU benchmark.
    add_executable(ludus_voxel_bounds_gpu_tests tests/voxel_bounds_gpu_tests.cpp)
    target_link_libraries(ludus_voxel_bounds_gpu_tests PRIVATE Ludus::GraphicsRenderer Ludus::ContentVoxel
        Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    target_include_directories(ludus_voxel_bounds_gpu_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    ludus_apply_project_defaults(ludus_voxel_bounds_gpu_tests)
    ludus_enable_test_exceptions(ludus_voxel_bounds_gpu_tests)
    set(voxel_bounds_includes "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders")
    foreach(voxel_mode_entry IN ITEMS "bare:0" "chebyshev:1" "directional:2")
        string(REPLACE ":" ";" voxel_mode_parts "${voxel_mode_entry}")
        list(GET voxel_mode_parts 0 voxel_mode_name)
        list(GET voxel_mode_parts 1 voxel_mode_value)
        foreach(voxel_ray_entry IN ITEMS "primary:0" "secondary:1")
            string(REPLACE ":" ";" voxel_ray_parts "${voxel_ray_entry}")
            list(GET voxel_ray_parts 0 voxel_ray_name)
            list(GET voxel_ray_parts 1 voxel_ray_value)
            ludus_compile_shader(TARGET ludus_voxel_bounds_gpu_tests
                NAME "voxel_bounds_${voxel_mode_name}_${voxel_ray_name}"
                COMPUTE ComputeMain
                SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/voxel_bounds_gpu.lusl"
                INCLUDES "${voxel_bounds_includes}"
                DEFINES "LUDUS_VOXEL_BOUND_MODE=${voxel_mode_value}"
                        "LUDUS_VOXEL_SECONDARY=${voxel_ray_value}"
                        "LUDUS_VOXEL_COUNT=0")
            ludus_compile_shader(TARGET ludus_voxel_bounds_gpu_tests
                NAME "voxel_bounds_${voxel_mode_name}_${voxel_ray_name}_count"
                COMPUTE ComputeMain
                SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/voxel_bounds_gpu.lusl"
                INCLUDES "${voxel_bounds_includes}"
                DEFINES "LUDUS_VOXEL_BOUND_MODE=${voxel_mode_value}"
                        "LUDUS_VOXEL_SECONDARY=${voxel_ray_value}"
                        "LUDUS_VOXEL_COUNT=1")
        endforeach()
    endforeach()
    if(APPLE)
        target_compile_definitions(ludus_voxel_bounds_gpu_tests PRIVATE LUDUS_TEST_METAL=1)
    endif()
    add_test(NAME ludus_voxel_bounds_gpu_tests COMMAND ludus_voxel_bounds_gpu_tests)
    set_tests_properties(ludus_voxel_bounds_gpu_tests PROPERTIES LABELS "renderer;gpu;compute")
    # RS4: staged render-script writes, an optional two-level sum branch and later-render feedback
    # against a static control (docs/development/render-graph-authoring.md#stage-script-writes-and-optional-gpu-work).
    add_executable(ludus_render_script_work_tests tests/render_script_work_tests.cpp)
    target_link_libraries(ludus_render_script_work_tests PRIVATE Ludus::GraphicsRenderer Ludus::RenderScriptStaging
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_render_script_work_tests)
    ludus_enable_test_exceptions(ludus_render_script_work_tests)
    ludus_compile_renderer_shaders(TARGET ludus_render_script_work_tests SHADERS renderer_script_writes renderer_script_sum)
    ludus_compile_shader(TARGET ludus_render_script_work_tests NAME render_script_expose
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_script_expose.lusl" COMPUTE ComputeMain)
    if(APPLE)
        target_compile_definitions(ludus_render_script_work_tests PRIVATE LUDUS_TEST_METAL=1)
    endif()
    add_test(NAME ludus_render_script_work_tests COMMAND ludus_render_script_work_tests)
    set_tests_properties(ludus_render_script_work_tests PROPERTIES LABELS "renderer;gpu;compute" TIMEOUT 120)
endif()

if(TARGET ludus_rhi_render_tests)
    set(light_transformer_fixture "${CMAKE_CURRENT_BINARY_DIR}/light-transformer.fixture")
    add_custom_command(OUTPUT "${light_transformer_fixture}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/light_transformer_fixture.py"
            --output "${light_transformer_fixture}"
        DEPENDS tests/light_transformer_fixture.py tests/light_transformer_golden.json
            "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/light_transformer.py"
            "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/detail/light_transformer_layout.h"
        COMMENT "Preparing independent Light Transformer decoder fixture" VERBATIM)
    add_custom_target(ludus_light_transformer_fixture DEPENDS "${light_transformer_fixture}")
    add_executable(ludus_light_transformer_render_tests tests/light_transformer_render_tests.cpp tests/light_transformer_encoder_tests.cpp tests/light_transformer_sparse_tests.cpp tests/light_transformer_graph_tests.cpp tests/light_transformer_lusl_tests.cpp)
    set(encoder_fixture "${CMAKE_CURRENT_BINARY_DIR}/light-transformer-encoder.fixture")
    set(encoder_asset "${CMAKE_CURRENT_BINARY_DIR}/light-transformer-encoder.llte")
    set(decoder_asset "${CMAKE_CURRENT_BINARY_DIR}/light-transformer-decoder.lltd")
    add_custom_command(OUTPUT "${encoder_fixture}" "${encoder_asset}" "${decoder_asset}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/light_transformer_encoder_fixture.py"
            --encoder "${encoder_asset}" --fixture "${encoder_fixture}" --decoder "${decoder_asset}"
        DEPENDS tests/light_transformer_encoder_fixture.py tests/light_transformer_encoder_golden.json
            tests/light_transformer_fixture.py
            "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/light_transformer.py"
            "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/light_transformer_encoder.py"
            "${PROJECT_SOURCE_DIR}/modules/content/render_graph_format/include/ludus/content/render_graph_format/detail/light_transformer_encoder_layout.h"
        VERBATIM)
    add_custom_target(ludus_light_transformer_encoder_fixture DEPENDS "${encoder_fixture}" "${encoder_asset}" "${decoder_asset}")
    add_dependencies(ludus_light_transformer_render_tests ludus_light_transformer_fixture ludus_light_transformer_encoder_fixture)
    set(light_transformer_staged "${CMAKE_CURRENT_BINARY_DIR}/rg2-inputs/light_transformer_graph")
    ludus_stage_render_graph_fixture("${CMAKE_CURRENT_SOURCE_DIR}/render_graphs/light_transformer" "${light_transformer_staged}")
    ludus_compile_render_graph(TARGET ludus_light_transformer_render_tests NAME light_transformer_graph
        MANIFEST "${light_transformer_staged}/main.lushader.json" RUNTIME_PACKAGE)
    add_custom_target(ludus_light_transformer_preview_fixture DEPENDS "${light_transformer_graph_RUNTIME_PACKAGE}" "${encoder_asset}" "${decoder_asset}")
    set_target_properties(ludus_light_transformer_preview_fixture PROPERTIES
        ENCODER_ASSET "${encoder_asset}" DECODER_ASSET "${decoder_asset}" GRAPH_PACKAGE "${light_transformer_graph_RUNTIME_PACKAGE}")
    cmake_path(GET light_transformer_graph_RUNTIME_PACKAGE PARENT_PATH light_transformer_package_directory)
    target_compile_definitions(ludus_light_transformer_render_tests PRIVATE
        "LUDUS_LIGHT_TRANSFORMER_ENCODER_ASSET=\"${encoder_asset}\""
        "LUDUS_LIGHT_TRANSFORMER_DECODER_ASSET=\"${decoder_asset}\""
        "LUDUS_LIGHT_TRANSFORMER_ENCODER_FIXTURE=\"${encoder_fixture}\""
        "LUDUS_LIGHT_TRANSFORMER_PACKAGE_DIRECTORY=\"${light_transformer_package_directory}\""
        "LUDUS_LIGHT_TRANSFORMER_PACKAGE_FILE=\"${light_transformer_graph_RUNTIME_PACKAGE}\"")
    target_link_libraries(ludus_light_transformer_render_tests PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime Catch2::Catch2WithMain)
    target_compile_definitions(ludus_light_transformer_render_tests PRIVATE
        "LUDUS_LIGHT_TRANSFORMER_TEST_FIXTURE=\"${light_transformer_fixture}\"")
    ludus_apply_project_defaults(ludus_light_transformer_render_tests)
    ludus_enable_test_exceptions(ludus_light_transformer_render_tests)
    ludus_compile_renderer_shaders(TARGET ludus_light_transformer_render_tests SHADERS renderer_composite renderer_light_transformer_decoder renderer_light_transformer_encoder renderer_light_transformer_encoded_queries)
    # The [lusl] parity cases run each LUSL recipe beside its Slang original on one device.
    ludus_compile_renderer_slang_baselines(ludus_light_transformer_render_tests renderer_light_transformer_decoder
        renderer_light_transformer_encoder renderer_light_transformer_encoded_queries)
    if(APPLE)
        target_compile_definitions(ludus_light_transformer_render_tests PRIVATE LUDUS_TEST_METAL=1)
    endif()
    add_test(NAME ludus_light_transformer_render_tests COMMAND ludus_light_transformer_render_tests)
    set_tests_properties(ludus_light_transformer_render_tests PROPERTIES LABELS "renderer;gpu;compute;light-transformer")
endif()

if(LUDUS_BUILD_TESTS AND APPLE AND LUDUS_SLANG_COMPILER AND LUDUS_SPIRV_CROSS)
    include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/dedicated_ray/graph.cmake")
    ludus_add_dedicated_ray_consumer(ludus_dedicated_ray_acceptance)
endif()

# Opt-in native Crossing Sheets benchmark, driven by scripts/python/benchmark_transparency.py.
# Its Catch2 driver enables exceptions, so the target keeps the _tests suffix ludus_compile_policy requires.
if(TARGET ludus_rhi_render_tests AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(ludus_transparency_trial_tests tests/transparency_trial.cpp)
    target_link_libraries(ludus_transparency_trial_tests PRIVATE Ludus::GraphicsRhi Ludus::FoundationThreading
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_transparency_trial_tests)
    ludus_enable_test_exceptions(ludus_transparency_trial_tests)
    target_compile_definitions(ludus_transparency_trial_tests PRIVATE
        "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
    foreach(stage IN ITEMS Object Count Build Sort Resolve Display Coverage Mask)
        ludus_compile_shader(TARGET ludus_transparency_trial_tests NAME "transparency_${stage}"
            SOURCE tests/transparency_trial.slang VERTEX VertexMain FRAGMENT "${stage}Main" RASTER RASTER_STORAGE
            INCLUDES "${PROJECT_SOURCE_DIR}/modules/foundation/math/shaders"
            DEPENDS tests/transparency_layout.h)
    endforeach()
endif()
