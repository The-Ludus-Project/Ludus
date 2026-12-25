# Installed-SDK layered terrain material: the native GPU suite's scenes, drawn through the installed clustered raster
# recipe and compared with the same CPU oracle. The scene source is the renderer module's test source, compiled here
# against the installed SDK. In a browser build the page lands beside the raster consumers, so the raster browser suite
# runs it (browser-suites.json). It also configures alone, which needs neither the text nor the UI modules.
cmake_minimum_required(VERSION 3.29)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(LudusTerrainLayersConsumer LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()
find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer FoundationTime)
set(ludus_renderer_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/graphics/renderer/tests")
add_executable(ludus_sdk_terrain_layers_consumer ../terrain_layers.cpp "${ludus_renderer_tests}/terrain_layers_oracle.cpp")
target_include_directories(ludus_sdk_terrain_layers_consumer PRIVATE "${ludus_renderer_tests}")
target_link_libraries(ludus_sdk_terrain_layers_consumer PRIVATE Ludus::GraphicsRenderer Ludus::FoundationTime)
target_compile_options(ludus_sdk_terrain_layers_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_terrain_layers_consumer SHADERS
    renderer_flat renderer_composite renderer_shadow renderer_output
    renderer_clustered_authored_debug renderer_clustered_authored_debug_shadow)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_terrain_layers_consumer PRIVATE
        -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_terrain_layers_consumer PROPERTIES
        OUTPUT_NAME terrain_layers SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    configure_file(../terrain_layers.html "${CMAKE_BINARY_DIR}/terrain_layers.html" COPYONLY)
else()
    add_test(NAME ludus_sdk_terrain_layers_consumer COMMAND ludus_sdk_terrain_layers_consumer)
    set_tests_properties(ludus_sdk_terrain_layers_consumer PROPERTIES LABELS "terrain;gpu;build-contract" TIMEOUT 300)
endif()
