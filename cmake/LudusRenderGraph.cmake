include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/LudusDependencies.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/LudusRendererShaders.cmake")

# Every file the render-graph helper reads, named as the SDK installs them flat in its shaders
# directory. Returns the names in <out>; ludus_compile_render_graph depends on each one.
function(_ludus_render_graph_helper_files out)
    ludus_get_renderer_shader_roots(renderer_directory renderer_includes)
    file(READ "${renderer_directory}/recipes.json" renderer_recipes)
    set(helper_files compile_shader.py compile_raster.py compile_graph_stage.py compile_metal_ray.py native_worker.py cpu_kernel_prelude.h
        recipes.json renderer_environment_layout.h probe_volume_layout.h renderer_gpu_preview_layout.h native_metal_ray.slang
        renderer_clear_coat_trial.lusl renderer_lit.luslh renderer_lit_bindings.slang renderer_deferred_lighting_bindings.slang lighting_layout.luslh
        renderer_environment_layout.luslh probe_volume_layout.luslh deferred_layout.luslh deferred_binding_slots.luslh
        renderer_atmosphere_layout.luslh terrain_layer_layout.luslh
        renderer_skinning.luslh renderer_skinning_bindings.slang skinning_layout.luslh skinning_layout.h
        foliage_wind.luslh renderer_foliage_wind_bindings.slang foliage_wind_layout.luslh foliage_wind_layout.h
        renderer_surface_functions.slang renderer_eye.slang material_scattering.slang material_program.slang material_program.h coated_diffuse.slang dielectric.slang coated_diffuse_layout.h conductor_spectrum.h material.h scene_shader.slang stochastic_reuse.slang primary_hit_record.slang scene_query.slang scene_analytic.slang scene_field.slang emitter_chord.slang scene_edge_hit.slang scene_edge_visibility.slang scene_detector.slang scene_payload.slang visibility_buffer.slang ray_shader.slang
        ray_shader.luslh foundation_math.luslh scene_shader.luslh scene_payload.luslh scene_triangle_queries.luslh renderer_deferred_fullscreen.luslh
        triangle_loop_queries.luslh compute_bvh_queries.luslh query_providers.json
        spatial_antialiasing.luslh
        wave_scene_layout.h wave_scene_queries.slang wave_connection_layout.h wave_connection.slang wave_field.slang wave_utd_edge.slang wave_sampling.slang wave_polarization.slang wave_polarization_layout.h wave_sampling_layout.h wave_edge_diffraction.slang wave_fraunhofer_diffraction.slang wave_relay.slang wave_reference_scene.slang elliptical_cone.slang spectral_sensor.slang spectral_sensor_layout.h
        ray_triangle_loop.slang ray_line_visibility.slang ray_bvh_nodes.slang ray_bvh_box.slang ray_bvh_traversal.slang renderer_reference_layout.h scene_data.h
        scene_shader_layout.h scene_query_layout.h virtual_detector_layout.h lighting_layout.h deferred_layout.h deferred_binding_slots.inc
        renderer_atmosphere_transport.slang renderer_atmosphere_surface.slang renderer_cloud_layer.slang
        renderer_aurora_layer.slang renderer_voxel_cloud.slang
        renderer_atmosphere_layout.h
        renderer_deferred_fullscreen.slang renderer_mesh_lights.slang renderer_shadow_depth.slang
        display_tone_mapping.slang math.slang complex.slang double_float.slang raster_bindings.slang metal_ray_pipeline_layout.h
        aperture.slang projected_solid_angle.slang linearly_transformed_cosine.slang weighted_reservoir.slang stochastic_pairwise_mis.slang multiple_importance.slang orthonormal_basis.slang ray_triangle.slang metropolis.slang gaussian.slang shading_normal.slang ltc_table.slang
        prepared_categorical.slang prepared_categorical_layout.h
        ltc_table_layout.h metropolis_layout.h geometry_sampling_layout.h photon_layout.h
        renderer_light_transformer_query.slang light_transformer_layout.h light_transformer_encoder_layout.h
        point_search.slang point_search_layout.h
        shader_toolchain.json spirv_cross_toolchain.json)
    set(manifests "${renderer_recipes}")
    # Source-tree tests may stage a replacement recipe manifest (_LUDUS_RENDER_GRAPH_RECIPE_MANIFEST, see
    # _ludus_stage_render_graph_helpers); its sources, and the lit body its Slang originals include, are helpers too.
    if(_LUDUS_RENDER_GRAPH_RECIPE_MANIFEST)
        file(READ "${_LUDUS_RENDER_GRAPH_RECIPE_MANIFEST}" replacement_recipes)
        list(APPEND manifests "${replacement_recipes}")
        list(APPEND helper_files renderer_lit.slang)
    endif()
    foreach(manifest IN LISTS manifests)
        foreach(recipe renderer_gpu_preview renderer_gpu_preview_image renderer_authored renderer_authored_shadow renderer_clustered_authored renderer_clustered_authored_shadow renderer_deferred_material renderer_deferred_lighting renderer_atmosphere_deferred renderer_deferred_depth renderer_flat renderer_output renderer_shadow)
            string(JSON source GET "${manifest}" "${recipe}" source)
            list(APPEND helper_files "${source}")
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES helper_files)
    set(${out} "${helper_files}" PARENT_SCOPE)
endfunction()

# Source tree only: copy every helper file from its single owner into <destination>, the
# installed SDK's flat shaders layout. Editor tests stage the same set for their substitute SDKs.
function(_ludus_stage_render_graph_helpers destination)
    if(NOT EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python/ludus_tools/render_graph_build.py")
        message(FATAL_ERROR "Render graph helpers are staged only from the Ludus source tree")
    endif()
    _ludus_render_graph_helper_files(helper_files)
    ludus_get_renderer_shader_roots(renderer_directory renderer_includes)
    file(MAKE_DIRECTORY "${destination}")
    # The source tree spreads the helper over the renderer include roots; each name has one owner.
    # configure_file reruns CMake when a source changes, and rewrites the copy only if its content does.
    set(helper_roots "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/shaders" "${renderer_directory}" ${renderer_includes}
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../config")
    foreach(name IN LISTS helper_files)
        set(owners)
        foreach(directory IN LISTS helper_roots)
            if(EXISTS "${directory}/${name}")
                list(APPEND owners "${directory}/${name}")
            endif()
        endforeach()
        list(LENGTH owners owner_count)
        if(NOT owner_count EQUAL 1)
            message(FATAL_ERROR "Render graph helper ${name} needs exactly one source owner; found: ${owners}")
        endif()
        if(name STREQUAL "recipes.json" AND _LUDUS_RENDER_GRAPH_RECIPE_MANIFEST)
            # A test-only replacement manifest, for example one naming the retained Slang originals of LUSL recipes
            # so that a parity test can cook the same graph from both. Never set by SDK consumers.
            set(owners "${_LUDUS_RENDER_GRAPH_RECIPE_MANIFEST}")
        endif()
        configure_file("${owners}" "${destination}/${name}" COPYONLY)
    endforeach()
endfunction()

# Shared RG1 builder and RG2 lowering, also installed for relocated SDK consumers.
# Dependencies stay within ROOT; generated package/build output must be outside it.
# RUNTIME_PACKAGE also cooks <NAME>.lurgrt for RG3 runtime activation and sets
# <NAME>_RUNTIME_PACKAGE in the caller's scope to its absolute build-tree path.
# RUNTIME_FALLBACKS also cooks each named raster choice from the same accepted generation.
# <NAME>_<configuration>_RUNTIME_PACKAGE gives each choice's absolute build-tree path.
# Pass these packages to StageBrowserConfiguration in the same authored preference order.
# RAY_PATH_CAPTURE emits only the header of the diagnostic ray path capture variant;
# capture builds are never cooked into runtime packages. RAY_PATH_CAPTURE_PACKAGE (with
# RAY_PATH_CAPTURE) also cooks the editor-only diagnostic <NAME>.lurgrd and sets
# <NAME>_RAY_PATH_CAPTURE_PACKAGE in the caller's scope; runtime activation refuses it.
# CAPTURE_PROFILE_PACKAGE links the ray kernels with scene_interface.capture_visibility_queries and
# cooks the frame-capture-only <NAME>.lurgcp, setting <NAME>_CAPTURE_PROFILE_PACKAGE in the caller's
# scope; only RenderGraphPackage::DecodeCaptureProfile admits it.
# Style setting of LUSL program sources: strict (errors, the default), warn or off. It is
# project-wide: a game project sets it once, in its CMakeLists.txt or presets. The engine
# repository always builds strict.
set(LUDUS_LUSL_STYLE strict CACHE STRING "LUSL style setting for render-graph programs: strict, warn or off")
set_property(CACHE LUDUS_LUSL_STYLE PROPERTY STRINGS strict warn off)

function(ludus_compile_render_graph)
    cmake_parse_arguments(PARSE_ARGV 0 GRAPH "RUNTIME_PACKAGE;RAY_PATH_CAPTURE;RAY_PATH_CAPTURE_PACKAGE;CAPTURE_PROFILE_PACKAGE"
        "TARGET;NAME;MANIFEST;ROOT;CONFIGURATION" "RUNTIME_FALLBACKS")
    if(GRAPH_UNPARSED_ARGUMENTS OR NOT TARGET "${GRAPH_TARGET}" OR
       NOT GRAPH_NAME MATCHES "^[A-Za-z][A-Za-z0-9_]*$" OR NOT GRAPH_MANIFEST)
        message(FATAL_ERROR "ludus_compile_render_graph requires TARGET NAME MANIFEST; optional ROOT CONFIGURATION")
    endif()
    if((GRAPH_RUNTIME_FALLBACKS AND NOT GRAPH_RUNTIME_PACKAGE) OR "RUNTIME_FALLBACKS" IN_LIST GRAPH_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "ludus_compile_render_graph: RUNTIME_FALLBACKS needs named configurations and RUNTIME_PACKAGE")
    endif()
    if(GRAPH_RUNTIME_PACKAGE AND GRAPH_RAY_PATH_CAPTURE)
        message(FATAL_ERROR "ludus_compile_render_graph: RAY_PATH_CAPTURE builds emit a header, never a RUNTIME_PACKAGE")
    endif()
    if(GRAPH_RAY_PATH_CAPTURE_PACKAGE AND NOT GRAPH_RAY_PATH_CAPTURE)
        message(FATAL_ERROR "ludus_compile_render_graph: RAY_PATH_CAPTURE_PACKAGE requires RAY_PATH_CAPTURE")
    endif()
    if(GRAPH_CAPTURE_PROFILE_PACKAGE AND (GRAPH_RUNTIME_PACKAGE OR GRAPH_RAY_PATH_CAPTURE))
        message(FATAL_ERROR "ludus_compile_render_graph: CAPTURE_PROFILE_PACKAGE is its own build, without "
                            "RUNTIME_PACKAGE or RAY_PATH_CAPTURE")
    endif()
    get_filename_component(manifest "${GRAPH_MANIFEST}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT GRAPH_ROOT)
        get_filename_component(GRAPH_ROOT "${manifest}" DIRECTORY)
    endif()
    get_filename_component(root "${GRAPH_ROOT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT GRAPH_CONFIGURATION)
        set(GRAPH_CONFIGURATION Default)
    endif()
    ludus_require_file("${manifest}" "Render graph compilation" "Restore the authored build manifest.")
    ludus_require_python("Render graph compilation")
    ludus_require_tool(LUDUS_SLANG_COMPILER "Render graph compilation" "Run ./scripts/shader-probe bootstrap" -version)
    set(driver "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/render_graph/build.py")
    set(package "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/render_graph")
    set(helper "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/shaders")
    _ludus_render_graph_helper_files(helper_files)
    if(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python/ludus_tools/render_graph_build.py")
        set(package "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python")
        # Build dependencies read only installed/tool/source files. Writable staging belongs to this target.
        set(helper "${CMAKE_CURRENT_BINARY_DIR}/ludus-graphs/${GRAPH_TARGET}/${GRAPH_NAME}/helper")
        _ludus_stage_render_graph_helpers("${helper}")
    endif()
    list(TRANSFORM helper_files PREPEND "${helper}/" OUTPUT_VARIABLE helper_dependencies)
    set(tools "${LUDUS_SLANG_COMPILER}")
    set(arguments)
    if(LUDUS_SHADER_WORKER_SOCKET)
        list(APPEND arguments --worker-socket "${LUDUS_SHADER_WORKER_SOCKET}")
        if(TARGET ludus-shader-worker)
            list(APPEND tools ludus-shader-worker)
        elseif(LUDUS_SHADER_WORKER_EXECUTABLE)
            list(APPEND tools "${LUDUS_SHADER_WORKER_EXECUTABLE}")
        endif()
    endif()
    # luslc lowers .lusl program sources: the build tree's target, else LUDUS_LUSLC, else the installed SDK's.
    if(TARGET luslc)
        list(APPEND arguments --luslc "$<TARGET_FILE:luslc>")
        list(APPEND tools luslc)
    elseif(LUDUS_LUSLC)
        # A cross build has neither; it names the host luslc (_ludus_resolve_luslc).
        list(APPEND arguments --luslc "${LUDUS_LUSLC}")
        list(APPEND tools "${LUDUS_LUSLC}")
    elseif(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../bin/luslc${CMAKE_EXECUTABLE_SUFFIX}")
        get_filename_component(luslc "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../bin/luslc${CMAKE_EXECUTABLE_SUFFIX}" ABSOLUTE)
        list(APPEND arguments --luslc "${luslc}")
        list(APPEND tools "${luslc}")
    endif()
    if(NOT LUDUS_LUSL_STYLE MATCHES "^(strict|warn|off)$")
        message(FATAL_ERROR "LUDUS_LUSL_STYLE is '${LUDUS_LUSL_STYLE}'; set it to strict, warn or off")
    endif()
    list(APPEND arguments --lusl-style "${LUDUS_LUSL_STYLE}")
    if(LUDUS_BUILD_FLAVOR MATCHES "^(Debug|Development)$" OR Ludus_BUILD_FLAVOR MATCHES "^(Debug|Development)$")
        list(APPEND arguments --bounds-checks)
    endif()
    if(LUDUS_SHADER_STAGE_CACHE)
        list(APPEND arguments --shared-stages "${LUDUS_SHADER_STAGE_CACHE}")
    endif()
    if(LUDUS_SPIRV_VALIDATOR)
        list(APPEND arguments --validator "${LUDUS_SPIRV_VALIDATOR}")
        list(APPEND tools "${LUDUS_SPIRV_VALIDATOR}")
    endif()
    if(LUDUS_SPIRV_CROSS)
        list(APPEND arguments --spirv-cross "${LUDUS_SPIRV_CROSS}")
        list(APPEND tools "${LUDUS_SPIRV_CROSS}" "${LUDUS_SPIRV_CROSS}.build.json")
    endif()
    # A dxil profile compiles with the pinned DXC, which runs only on a Windows host.
    if(LUDUS_DXC_DIRECTORY AND CMAKE_HOST_WIN32)
        list(APPEND arguments --dxc-path "${LUDUS_DXC_DIRECTORY}")
        list(APPEND tools "${LUDUS_DXC_DIRECTORY}/dxcompiler.dll" "${LUDUS_DXC_DIRECTORY}/dxil.dll")
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/ludus-graphs/${GRAPH_TARGET}/${GRAPH_NAME}")
    cmake_path(IS_PREFIX root "${output}" NORMALIZE is_output_inside_root)
    if(is_output_inside_root)
        message(FATAL_ERROR "Render graph ROOT must be a dedicated source directory outside generated output")
    endif()
    get_property(registered TARGET "${GRAPH_TARGET}" PROPERTY LUDUS_RENDER_GRAPH_NAMES)
    if(GRAPH_NAME IN_LIST registered)
        message(FATAL_ERROR "Duplicate render graph ${GRAPH_NAME} for ${GRAPH_TARGET}")
    endif()
    set_property(TARGET "${GRAPH_TARGET}" APPEND PROPERTY LUDUS_RENDER_GRAPH_NAMES "${GRAPH_NAME}")
    file(GLOB_RECURSE inputs CONFIGURE_DEPENDS LIST_DIRECTORIES false "${root}/*")
    file(GLOB modules "${package}/ludus_tools/render_graph*.py")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/ludus-graphs/${GRAPH_TARGET}/${GRAPH_NAME}")
    set(outputs "${output}/${GRAPH_NAME}.h")
    if(GRAPH_RAY_PATH_CAPTURE)
        list(APPEND arguments --ray-path-capture)
    endif()
    if(GRAPH_RAY_PATH_CAPTURE_PACKAGE)
        list(APPEND arguments --ray-path-capture-package "${output}/${GRAPH_NAME}.lurgrd")
        list(APPEND outputs "${output}/${GRAPH_NAME}.lurgrd" "${output}/${GRAPH_NAME}.lurgrd.resources.json")
        set(${GRAPH_NAME}_RAY_PATH_CAPTURE_PACKAGE "${output}/${GRAPH_NAME}.lurgrd" PARENT_SCOPE)
    endif()
    if(GRAPH_CAPTURE_PROFILE_PACKAGE)
        list(APPEND arguments --capture-profile --capture-profile-package "${output}/${GRAPH_NAME}.lurgcp")
        list(APPEND outputs "${output}/${GRAPH_NAME}.lurgcp" "${output}/${GRAPH_NAME}.lurgcp.resources.json")
        set(${GRAPH_NAME}_CAPTURE_PROFILE_PACKAGE "${output}/${GRAPH_NAME}.lurgcp" PARENT_SCOPE)
    endif()
    if(GRAPH_RUNTIME_PACKAGE)
        list(APPEND arguments --runtime-package "${output}/${GRAPH_NAME}.lurgrt")
        list(APPEND outputs "${output}/${GRAPH_NAME}.lurgrt" "${output}/${GRAPH_NAME}.lurgrt.resources.json")
        set(${GRAPH_NAME}_RUNTIME_PACKAGE "${output}/${GRAPH_NAME}.lurgrt" PARENT_SCOPE)
        set(configurations "${GRAPH_CONFIGURATION}")
        foreach(fallback IN LISTS GRAPH_RUNTIME_FALLBACKS)
            if(NOT fallback MATCHES "^[A-Za-z][A-Za-z0-9_]*$" OR fallback IN_LIST configurations)
                message(FATAL_ERROR "ludus_compile_render_graph: invalid or duplicate fallback configuration '${fallback}'")
            endif()
            list(APPEND configurations "${fallback}")
            set(fallback_path "${output}/${GRAPH_NAME}-${fallback}.lurgrt")
            list(APPEND arguments --runtime-fallback "${fallback}" "${fallback_path}")
            list(APPEND outputs "${fallback_path}" "${fallback_path}.resources.json")
            set(${GRAPH_NAME}_${fallback}_RUNTIME_PACKAGE "${fallback_path}" PARENT_SCOPE)
        endforeach()
    endif()
    add_custom_command(OUTPUT ${outputs}
        COMMAND "${CMAKE_COMMAND}" -E env "PYTHONPATH=${package}" "${Python3_EXECUTABLE}" "${driver}"
            --manifest "${manifest}" --root "${root}" --output "${output}/package"
            --header "${output}/${GRAPH_NAME}.h" --name "${GRAPH_NAME}" --configuration "${GRAPH_CONFIGURATION}"
            --helper "${helper}" --compiler "${LUDUS_SLANG_COMPILER}" ${arguments}
        DEPENDS ${inputs} ${modules} ${tools} "${driver}"
            "${package}/ludus_tools/buildlock.py" "${package}/ludus_tools/errors.py" ${helper_dependencies}
        VERBATIM)
    target_sources(${GRAPH_TARGET} PRIVATE "${output}/${GRAPH_NAME}.h")
    target_include_directories(${GRAPH_TARGET} PRIVATE "${output}")
endfunction()
