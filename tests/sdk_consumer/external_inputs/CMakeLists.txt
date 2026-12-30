cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(ExternalInputConsumer LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS RenderScriptStaging GraphicsRenderer WorldData WorldDataPublication WorldPreparation)
    enable_testing()
endif()

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(graph "${CMAKE_CURRENT_BINARY_DIR}/source")
if(APPLE)
    set(profiles metal)
else()
    set(profiles spirv)
endif()
# Ninja rejects a dependency that another directory spells differently, so name each input by its normal path.
cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH fixtures)
file(GLOB_RECURSE inputs CONFIGURE_DEPENDS "${fixtures}/rg2/native_edge_table/*")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${inputs} "${fixtures}/world_records/records.luslh"
    prepare.py directions.lusl probe.lusl pair.lusl knife.lusl knife_cell.luslh)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/prepare.py" "${graph}" ${profiles}
                COMMAND_ERROR_IS_FATAL ANY)
ludus_add_world_data_producer(ludus_edge_projection SCHEMA edges.json SOURCE edges.cpp)
add_executable(ludus_sdk_external_inputs main.cpp preparation.cpp knife.cpp)
target_compile_features(ludus_sdk_external_inputs PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_external_inputs PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_external_inputs PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_external_inputs PRIVATE ludus_edge_projection Ludus::RenderScriptStaging Ludus::GraphicsRenderer
    Ludus::WorldDataPublication Ludus::WorldPreparation
    Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationThreading Ludus::FoundationLogging)
ludus_compile_shader(TARGET ludus_sdk_external_inputs NAME orient_edges SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/orient.lusl" COMPUTE OrientEdges)
ludus_compile_renderer_shaders(TARGET ludus_sdk_external_inputs SHADERS renderer_composite)
foreach(configuration Directions Probe Pair)
    string(TOLOWER "edge_${configuration}" name)
    ludus_compile_render_graph(TARGET ludus_sdk_external_inputs NAME ${name}
        MANIFEST "${graph}/main.lushader.json" CONFIGURATION ${configuration} RUNTIME_PACKAGE)
endforeach()
ludus_compile_render_graph(TARGET ludus_sdk_external_inputs NAME edge_knife
    MANIFEST "${graph}-knife/main.lushader.json" CONFIGURATION Knife RUNTIME_PACKAGE)
add_test(NAME ludus_sdk_ray_storage_external_inputs COMMAND ludus_sdk_external_inputs
    "${edge_directions_RUNTIME_PACKAGE}" "${edge_probe_RUNTIME_PACKAGE}" "${edge_pair_RUNTIME_PACKAGE}"
    "${edge_knife_RUNTIME_PACKAGE}")
# A machine without a graphics adapter skips with 77.
set_tests_properties(ludus_sdk_ray_storage_external_inputs PROPERTIES
    LABELS "renderer;gpu" TIMEOUT 210 SKIP_RETURN_CODE 77)

# A standalone copy of the knife example need not carry the screen and integration fixtures.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    if(NOT EXISTS "${fixtures}/slit_world.hpp")
        return()
    endif()
    find_package(Ludus CONFIG REQUIRED COMPONENTS WorldBoundaries)
endif()

# Run the same mapped detector as the Editor, with the installed sample layout and footprint resolve.
if(TARGET ludus_graphics_renderer)
    set(detector_template "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/render_graphs/virtual_detector")
else()
    set(detector_template "${Ludus_DIR}/render_graph/templates/virtual_detector")
endif()
file(GLOB_RECURSE detector_inputs CONFIGURE_DEPENDS "${detector_template}/*")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${detector_inputs} prepare_slits.py slits.lusl)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/prepare_slits.py"
    "${graph}-slits" "${detector_template}" ${profiles} COMMAND_ERROR_IS_FATAL ANY)
add_executable(ludus_sdk_slits slits.cpp)
target_compile_features(ludus_sdk_slits PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_slits PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_slits PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_slits PRIVATE Ludus::GraphicsRenderer Ludus::WorldBoundaries Ludus::WorldDataPublication
    Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationThreading Ludus::FoundationLogging)
ludus_compile_renderer_shaders(TARGET ludus_sdk_slits SHADERS renderer_composite)
ludus_compile_render_graph(TARGET ludus_sdk_slits NAME slits MANIFEST "${graph}-slits/main.lushader.json" RUNTIME_PACKAGE)
add_test(NAME ludus_sdk_ray_storage_slits COMMAND ludus_sdk_slits "${slits_RUNTIME_PACKAGE}")
set_tests_properties(ludus_sdk_ray_storage_slits PROPERTIES LABELS "renderer;gpu" TIMEOUT 210 SKIP_RETURN_CODE 77)
