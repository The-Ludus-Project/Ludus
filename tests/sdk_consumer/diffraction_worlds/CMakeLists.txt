# The shipped diffraction Worlds (issues 4165 and 4167), measured from their saved files by the installed CPU reference
# and the installed Virtual detector graph.
cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(LudusDiffractionWorldsConsumer LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer FoundationFilesystem FoundationHash FoundationLogging FoundationMath
        FoundationMemory FoundationParsingJson FoundationThreading FoundationTime)
    enable_testing()
endif()
if(APPLE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\"]")
else()
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\"]")
endif()

add_executable(ludus_sdk_diffraction_worlds main.cpp mixed.cpp)
target_compile_features(ludus_sdk_diffraction_worlds PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_diffraction_worlds PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_diffraction_worlds PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_diffraction_worlds PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem Ludus::FoundationHash
    Ludus::FoundationLogging Ludus::FoundationMath Ludus::FoundationMemory Ludus::FoundationParsingJson
    Ludus::FoundationThreading Ludus::FoundationTime)
ludus_compile_renderer_shaders(TARGET ludus_sdk_diffraction_worlds SHADERS renderer_composite)

set(diffraction_template "${Ludus_DIR}/render_graph/templates/virtual_detector")
set(diffraction_staged "${CMAKE_CURRENT_BINARY_DIR}/virtual_detector")
file(COPY "${diffraction_template}/" DESTINATION "${diffraction_staged}" PATTERN "*.in" EXCLUDE)
configure_file("${diffraction_template}/main.lushader.json.in" "${diffraction_staged}/main.lushader.json" @ONLY)
ludus_compile_render_graph(TARGET ludus_sdk_diffraction_worlds NAME diffraction_worlds
    MANIFEST "${diffraction_staged}/main.lushader.json" RUNTIME_PACKAGE)

cmake_path(GET diffraction_worlds_RUNTIME_PACKAGE PARENT_PATH diffraction_package_directory)
cmake_path(GET diffraction_worlds_RUNTIME_PACKAGE FILENAME diffraction_package_file)
set(diffraction_authoring "${CMAKE_CURRENT_SOURCE_DIR}/../../scenes/diffraction/virtual-detector/authoring")
foreach(diffraction_world IN ITEMS knife-edge single-slit double-slit)
    string(REPLACE "-" "_" diffraction_name "${diffraction_world}")
    add_test(NAME ludus_sdk_diffraction_${diffraction_name} COMMAND ludus_sdk_diffraction_worlds
        "${diffraction_package_directory}" "${diffraction_package_file}"
        "${diffraction_authoring}" "${diffraction_world}.world.json")
    # No adapter skips with 77 after the CPU reference has passed.
    set_tests_properties(ludus_sdk_diffraction_${diffraction_name} PROPERTIES TIMEOUT 210 SKIP_RETURN_CODE 77)
endforeach()

# Reuse the installed detector's buffer and query contracts. Only the qualification kernels differ.
set(slice_staged "${CMAKE_CURRENT_BINARY_DIR}/optical_slice")
file(COPY "${diffraction_template}/" DESTINATION "${slice_staged}" PATTERN "*.in" EXCLUDE
    PATTERN "measure.lusl" EXCLUDE PATTERN "resolve.lusl" EXCLUDE)
configure_file("${diffraction_template}/main.lushader.json.in" "${slice_staged}/main.lushader.json" @ONLY)
# The boundary selection is independent of visibility. Both query collections retain the Field provider.
function(bind_query_collections directory triangles roles)
    file(READ "${directory}/main.lushader.json" query_manifest)
    string(JSON query_manifest SET "${query_manifest}" version 2)
    set(operations [[
        [{"id":"Closest","role":"surface","version":2,"cardinality":"Collection",
          "providers":["@triangles@","Analytic","Field"],"reducer":"NearestSurface"},
         {"id":"Visibility","role":"blocker","version":2,"cardinality":"Collection",
          "providers":["@triangles@","Analytic","Field"],"reducer":"AnyBlocker"}]
    ]])
    string(CONFIGURE "${operations}" providers @ONLY)
    string(JSON query_manifest SET "${query_manifest}" operations "${providers}")
    string(JSON query_count LENGTH "${query_manifest}" techniques)
    math(EXPR query_ray "${query_count} - 1")
    string(JSON query_manifest SET "${query_manifest}" techniques ${query_ray} scene_interface query_collections
        [[{"surface":"Closest","blocker":"Visibility"}]])
    string(JSON query_manifest REMOVE "${query_manifest}" techniques ${query_ray} scene_interface scene_query_providers)
    file(WRITE "${directory}/main.lushader.json" "${query_manifest}")
    file(READ "${directory}/main.lurender.json" graph)
    string(JSON graph SET "${graph}" configurations 0 nodes 0 domains "${roles}")
    file(WRITE "${directory}/main.lurender.json" "${graph}")
endfunction()
bind_query_collections("${slice_staged}" TriangleBvh [[{"blocker":["Opaque","Analytic","Field"]}]])
foreach(kernel IN ITEMS measure resolve)
    configure_file("optical_slice/${kernel}.lusl" "${slice_staged}/main_shaders/${kernel}.lusl" COPYONLY)
endforeach()
configure_file("${Ludus_DIR}/shaders/virtual_detector_layout.luslh"
    "${slice_staged}/main_shaders/virtual_detector_layout.luslh" COPYONLY)
ludus_compile_render_graph(TARGET ludus_sdk_diffraction_worlds NAME optical_slice
    MANIFEST "${slice_staged}/main.lushader.json" RUNTIME_PACKAGE)
cmake_path(GET optical_slice_RUNTIME_PACKAGE PARENT_PATH slice_package_directory)
cmake_path(GET optical_slice_RUNTIME_PACKAGE FILENAME slice_package_file)
add_test(NAME ludus_sdk_diffraction_optical_slice COMMAND ludus_sdk_diffraction_worlds
    "${slice_package_directory}" "${slice_package_file}" "${diffraction_authoring}" knife-edge.world.json --slice)
set_tests_properties(ludus_sdk_diffraction_optical_slice PROPERTIES TIMEOUT 210 SKIP_RETURN_CODE 77)

# The same path estimator, with only primary visibility and the triangle traversal varied.
set(primary "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/shared_primary")
set(RG2_TEST_PROFILES "${LUDUS_DEFAULT_RENDER_GRAPH_PROFILES}")
foreach(route IN ITEMS scan ray_only hybrid)
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/${route}")
    set(source "${route}")
    set(triangles TriangleBvh)
    if(route STREQUAL "scan")
        set(source ray_only)
        set(triangles TriangleScan)
    endif()
    file(COPY "${primary}/main_shaders" DESTINATION "${staged}")
    configure_file("${primary}/${source}.lurender.json" "${staged}/main.lurender.json" COPYONLY)
    configure_file("${primary}/${source}.lushader.json.in" "${staged}/main.lushader.json" @ONLY)
    if(route STREQUAL "scan")
        file(READ "${staged}/main.lurender.json" graph)
        string(REPLACE "ComputeBvh" "TriangleLoop" graph "${graph}")
        file(WRITE "${staged}/main.lurender.json" "${graph}")
    endif()
    bind_query_collections("${staged}" "${triangles}" [[
        {"blocker":["Opaque","Analytic","Field"],"surface":["Opaque","Analytic","Field"]}
    ]])
    ludus_compile_render_graph(TARGET ludus_sdk_diffraction_worlds NAME mixed_${route}
        MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
endforeach()
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
add_test(NAME ludus_sdk_diffraction_mixed_world COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/compare.py"
    "${Ludus_DIR}/render_graph" "${CMAKE_CURRENT_BINARY_DIR}/hybrid/main.lushader.json"
    "$<TARGET_FILE:ludus_sdk_diffraction_worlds>" "${CMAKE_CURRENT_BINARY_DIR}/comparison"
    "${mixed_scan_RUNTIME_PACKAGE}" "${mixed_ray_only_RUNTIME_PACKAGE}" "${mixed_hybrid_RUNTIME_PACKAGE}"
    "${optical_slice_RUNTIME_PACKAGE}")
set_tests_properties(ludus_sdk_diffraction_mixed_world PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
