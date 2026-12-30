cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(DirectionProposals LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer RenderScriptStaging WorldDataPublication)
    enable_testing()
endif()

add_executable(ludus_sdk_direction_proposals main.cpp)
target_compile_features(ludus_sdk_direction_proposals PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_direction_proposals PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_direction_proposals PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_direction_proposals PRIVATE Ludus::GraphicsRenderer Ludus::RenderScriptStaging
    Ludus::WorldDataPublication Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationThreading
    Ludus::FoundationLogging)
ludus_compile_renderer_shaders(TARGET ludus_sdk_direction_proposals SHADERS renderer_composite)
if(APPLE)
    set(RG2_TEST_PROFILES "[\"metal\"]")
else()
    set(RG2_TEST_PROFILES "[\"spirv\"]")
endif()
set(source "${CMAKE_CURRENT_SOURCE_DIR}/../rg2/direction_proposals")
set(graph "${CMAKE_CURRENT_BINARY_DIR}/graph")
foreach(file main.lurender.json main_shaders/geometry.slang main_shaders/color.slang
        main_shaders/estimate.luslh main_shaders/uniform.luslh main_shaders/cosine.luslh)
    configure_file("${source}/${file}" "${graph}/${file}" COPYONLY)
endforeach()
configure_file("${source}/main.lushader.json.in" "${graph}/main.lushader.json" @ONLY)
foreach(configuration Uniform Cosine)
    string(TOLOWER "proposal_${configuration}" name)
    ludus_compile_render_graph(TARGET ludus_sdk_direction_proposals NAME ${name}
        MANIFEST "${graph}/main.lushader.json" CONFIGURATION ${configuration} RUNTIME_PACKAGE)
endforeach()
add_test(NAME ludus_sdk_ray_storage_direction_proposals COMMAND ludus_sdk_direction_proposals
    "${proposal_uniform_RUNTIME_PACKAGE}" "${proposal_cosine_RUNTIME_PACKAGE}")
set_tests_properties(ludus_sdk_ray_storage_direction_proposals PROPERTIES LABELS "renderer;gpu"
    TIMEOUT 210 SKIP_RETURN_CODE 77)
