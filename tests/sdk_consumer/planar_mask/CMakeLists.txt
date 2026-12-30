cmake_minimum_required(VERSION 3.29)
# Also runnable as a detached consumer with just this project, the two host sources and rg2/planar_mask.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(LudusInstalledPlanarMask LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer FoundationFilesystem FoundationTime FoundationThreading FoundationLogging)
    enable_testing()
    if(APPLE)
        set(RG2_TEST_PROFILES "[\"metal\"]")
    else()
        set(RG2_TEST_PROFILES "[\"spirv\"]")
    endif()
endif()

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
set_tests_properties(ludus_sdk_planar_mask PROPERTIES TIMEOUT 420 SKIP_RETURN_CODE 77)
