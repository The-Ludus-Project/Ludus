# The shipped diffraction Worlds (issues 4165 and 4167), measured from their saved files by the installed CPU reference
# and the installed Virtual detector graph.
cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(LudusDiffractionWorldsConsumer LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer FoundationFilesystem FoundationLogging FoundationMath
        FoundationMemory FoundationParsingJson FoundationThreading FoundationTime)
    enable_testing()
endif()
if(APPLE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\"]")
else()
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\"]")
endif()

add_executable(ludus_sdk_diffraction_worlds main.cpp)
target_compile_features(ludus_sdk_diffraction_worlds PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_diffraction_worlds PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_diffraction_worlds PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_diffraction_worlds PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem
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
file(READ "${slice_staged}/main.lushader.json" slice_manifest)
string(JSON slice_manifest SET "${slice_manifest}" version 2)
string(JSON slice_manifest SET "${slice_manifest}" operations [[
    [{"id":"Closest","role":"surface","version":2,"cardinality":"Collection",
      "providers":["TriangleBvh","Analytic","Field"],"reducer":"NearestSurface"},
     {"id":"Visibility","role":"blocker","version":2,"cardinality":"Collection",
      "providers":["TriangleBvh","Analytic","Field"],"reducer":"AnyBlocker"}]
]])
string(JSON slice_count LENGTH "${slice_manifest}" techniques)
math(EXPR slice_ray "${slice_count} - 1")
string(JSON slice_manifest SET "${slice_manifest}" techniques ${slice_ray} scene_interface query_collections
    [[{"surface":"Closest","blocker":"Visibility"}]])
string(JSON slice_manifest REMOVE "${slice_manifest}" techniques ${slice_ray} scene_interface scene_query_providers)
file(WRITE "${slice_staged}/main.lushader.json" "${slice_manifest}")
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
