cmake_minimum_required(VERSION 3.29)
project(LudusDepthSeparation LANGUAGES CXX)

find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer Resources Content FoundationThreading FoundationTime)
add_executable(ludus_sdk_depth_separation capture.cpp)
target_compile_features(ludus_sdk_depth_separation PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_depth_separation PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_depth_separation PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_depth_separation PRIVATE Ludus::GraphicsRenderer Ludus::Resources Ludus::Content
    Ludus::FoundationThreading Ludus::FoundationTime)
ludus_compile_renderer_shaders(TARGET ludus_sdk_depth_separation SHADERS renderer_composite)
# Use the same lossless test-only readback shader as the source-tree sweep.
ludus_compile_shader(TARGET ludus_sdk_depth_separation NAME depth_separation_bits RASTER
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/graphics/renderer/tests/depth_bits.slang"
    VERTEX VSMain FRAGMENT PSMain)

cmake_path(GET Ludus_SDK_MANIFEST PARENT_PATH sdk_data_directory)
set(staged "${CMAKE_CURRENT_BINARY_DIR}/default")
file(COPY "${sdk_data_directory}/render-graphs/default/" DESTINATION "${staged}")
foreach(configuration IN ITEMS Default ZPrepass)
    ludus_compile_render_graph(TARGET ludus_sdk_depth_separation NAME depth_${configuration}
        MANIFEST "${staged}/main.lushader.json" CONFIGURATION "${configuration}" RUNTIME_PACKAGE)
    add_custom_command(TARGET ludus_sdk_depth_separation POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${depth_${configuration}_RUNTIME_PACKAGE}"
            "$<TARGET_FILE_DIR:ludus_sdk_depth_separation>/depth_${configuration}.lurgrt" VERBATIM)
endforeach()
