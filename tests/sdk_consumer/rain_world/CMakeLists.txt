cmake_minimum_required(VERSION 3.29)
project(RainWorld LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayPlayableWorld GraphicsRenderer Platform)
# Compile the Play application sources again, using only installed engine targets and recipes. The driver is the cliff
# trial's: it draws one Editor-prepared snapshot and measures it.
function(ludus_apply_project_defaults target)
    ludus_apply_app_policy(${target})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endfunction()
get_filename_component(sdk_data "${Ludus_SDK_MANIFEST}" DIRECTORY)
set(player ../../../apps/first_person_player)
add_executable(rain_player ../cliff_world/main.cpp ${player}/player_scene.cpp
    ${player}/../cooked_scene/cooked_scene.cpp ${player}/player_renderer.cpp ${player}/raster_trial.cpp)
target_include_directories(rain_player PRIVATE ${player})
target_link_libraries(rain_player PRIVATE Ludus::GameplayTraversal Ludus::GameplayPlayableWorld
    Ludus::GraphicsRenderer Ludus::Platform Ludus::FoundationFilesystem Ludus::FoundationTime
    Ludus::FoundationParsingJson Ludus::FoundationLogging Ludus::FoundationThreading Ludus::SceneFormat)
ludus_apply_project_defaults(rain_player)
# Assertions name source files; keep the build machine's folders out of the package.
get_filename_component(repository "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
target_compile_options(rain_player PRIVATE "-ffile-prefix-map=${repository}/=")
ludus_compile_renderer_shaders(TARGET rain_player SHADERS renderer_flat renderer_composite renderer_overlay)
ludus_compile_render_graph(TARGET rain_player NAME player_raster
    MANIFEST "${sdk_data}/render-graphs/default/main.lushader.json")

# Supply the same fixed-exposure graph to the Editor and both players.
include(../renderer/linear_graph.cmake)
set(linear "${CMAKE_CURRENT_BINARY_DIR}/linear")
file(COPY "${sdk_data}/render-graphs/default/" DESTINATION "${linear}")
ludus_disable_staged_tone_maps("${linear}")
ludus_compile_render_graph(TARGET rain_player NAME rain_linear
    MANIFEST "${linear}/main.lushader.json" RUNTIME_PACKAGE)
install(TARGETS rain_player RUNTIME DESTINATION bin)
install(FILES "${rain_linear_RUNTIME_PACKAGE}" DESTINATION share/rain-world RENAME linear.lurgrt)
