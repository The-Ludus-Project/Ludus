cmake_minimum_required(VERSION 3.29)
project(LightOverflow LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayPlayableWorld GraphicsRenderer Platform)
# The Raster graph authored in the Editor. The Editor test "[light-overflow]" writes it, the World and the Play package
# beside it when LUDUS_LIGHT_OVERFLOW_OUTPUT names a directory.
set(LUDUS_LIGHT_OVERFLOW_GRAPH "" CACHE FILEPATH "Editor-authored main.lushader.json")
if(NOT EXISTS "${LUDUS_LIGHT_OVERFLOW_GRAPH}")
    message(FATAL_ERROR "Set LUDUS_LIGHT_OVERFLOW_GRAPH to the graphs/Main/main.lushader.json that the Editor wrote.")
endif()
# Compile the Play application sources again, using only installed engine targets and recipes.
function(ludus_apply_project_defaults target)
    ludus_apply_app_policy(${target})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endfunction()
get_filename_component(sdk_data "${Ludus_SDK_MANIFEST}" DIRECTORY)
set(player ../../../apps/first_person_player)
add_executable(light_overflow main.cpp ${player}/player_scene.cpp
    ${player}/../cooked_scene/cooked_scene.cpp ${player}/player_renderer.cpp ${player}/raster_trial.cpp)
target_include_directories(light_overflow PRIVATE ${player})
target_link_libraries(light_overflow PRIVATE Ludus::GameplayTraversal Ludus::GameplayPlayableWorld
    Ludus::GraphicsRenderer Ludus::Platform Ludus::FoundationFilesystem Ludus::FoundationTime
    Ludus::FoundationParsingJson Ludus::FoundationLogging Ludus::FoundationThreading Ludus::SceneFormat)
ludus_apply_project_defaults(light_overflow)
ludus_compile_renderer_shaders(TARGET light_overflow SHADERS renderer_flat renderer_composite renderer_overlay)
ludus_compile_render_graph(TARGET light_overflow NAME player_raster
    MANIFEST "${sdk_data}/render-graphs/default/main.lushader.json")
ludus_compile_render_graph(TARGET light_overflow NAME authored_raster
    MANIFEST "${LUDUS_LIGHT_OVERFLOW_GRAPH}" RUNTIME_PACKAGE)
add_custom_command(TARGET light_overflow POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${authored_raster_RUNTIME_PACKAGE}" "${CMAKE_CURRENT_BINARY_DIR}/authored.lurgrt" VERBATIM)
