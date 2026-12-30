cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(WorldBoundaryConsumer LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer WorldBoundaries WorldDataPublication)
    enable_testing()
endif()

if(APPLE)
    set(RG2_TEST_PROFILES "[\"metal\"]")
else()
    set(RG2_TEST_PROFILES "[\"spirv\"]")
endif()
cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH fixtures)
set(graph "${CMAKE_CURRENT_BINARY_DIR}/source")
configure_file(main.lurender.json "${graph}/main.lurender.json" COPYONLY)
configure_file(main.lushader.json.in "${graph}/main.lushader.json" @ONLY)
foreach(shader color.lusl depth.lusl geometry.lusl)
    configure_file("${fixtures}/rg2/planar_mask/main_shaders/${shader}" "${graph}/main_shaders/${shader}" COPYONLY)
endforeach()
configure_file("${fixtures}/world_records/records.luslh" "${graph}/main_shaders/records.luslh" COPYONLY)
configure_file(main_shaders/boundary_probe.lusl "${graph}/main_shaders/boundary_probe.lusl" COPYONLY)
configure_file(main_shaders/boundary_probe.luslh "${graph}/main_shaders/boundary_probe.luslh" COPYONLY)

add_executable(ludus_sdk_world_boundaries main.cpp)
target_compile_features(ludus_sdk_world_boundaries PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_world_boundaries PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_world_boundaries PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_world_boundaries PRIVATE Ludus::GraphicsRenderer Ludus::WorldBoundaries
    Ludus::WorldDataPublication Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationThreading
    Ludus::FoundationLogging)
ludus_compile_renderer_shaders(TARGET ludus_sdk_world_boundaries SHADERS renderer_composite)
ludus_compile_render_graph(TARGET ludus_sdk_world_boundaries NAME world_boundaries
    MANIFEST "${graph}/main.lushader.json" RUNTIME_PACKAGE)
set(contours "${CMAKE_CURRENT_BINARY_DIR}/contours")
configure_file(contours.lurender.json "${contours}/main.lurender.json" COPYONLY)
configure_file(main.lushader.json.in "${contours}/main.lushader.json" @ONLY)
foreach(shader color.lusl depth.lusl geometry.lusl)
    configure_file("${fixtures}/rg2/planar_mask/main_shaders/${shader}" "${contours}/main_shaders/${shader}" COPYONLY)
endforeach()
configure_file(main_shaders/contour_probe.lusl "${contours}/main_shaders/boundary_probe.lusl" COPYONLY)
configure_file(main_shaders/contour_probe.luslh "${contours}/main_shaders/contour_probe.luslh" COPYONLY)
ludus_compile_render_graph(TARGET ludus_sdk_world_boundaries NAME world_contours
    MANIFEST "${contours}/main.lushader.json" RUNTIME_PACKAGE)
# The renderer SDK jobs select ray_storage tests by name.
add_test(NAME ludus_sdk_ray_storage_world_boundaries COMMAND ludus_sdk_world_boundaries
    "${world_boundaries_RUNTIME_PACKAGE}" "${world_contours_RUNTIME_PACKAGE}")
# A machine without a graphics adapter skips with 77.
set_tests_properties(ludus_sdk_ray_storage_world_boundaries PROPERTIES
    LABELS "renderer;gpu" TIMEOUT 210 SKIP_RETURN_CODE 77)
