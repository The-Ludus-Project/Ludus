cmake_minimum_required(VERSION 3.29)
project(CliffWorld LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayPlayableWorld GraphicsRenderer Platform GraphicsTerrain)
# verify.py needs the macOS application. layers_trial.py also takes the Linux player.
if(APPLE AND (NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR NOT Ludus_BUILD_FLAVOR STREQUAL "Release"))
    message(FATAL_ERROR "Use the macOS Release SDK for the Metal cliff trial.")
endif()

# Compile the Play application sources again, using only installed engine targets and recipes.
function(ludus_apply_project_defaults target)
    ludus_apply_app_policy(${target})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endfunction()
get_filename_component(sdk_data "${Ludus_SDK_MANIFEST}" DIRECTORY)
set(player ../../../apps/first_person_player)
add_executable(cliff_player main.cpp ${player}/player_scene.cpp ${player}/../cooked_scene/cooked_scene.cpp ${player}/player_renderer.cpp ${player}/raster_trial.cpp)
target_include_directories(cliff_player PRIVATE ${player})
target_link_libraries(cliff_player PRIVATE Ludus::GameplayTraversal Ludus::GameplayPlayableWorld
    Ludus::GraphicsRenderer Ludus::Platform Ludus::FoundationFilesystem Ludus::FoundationTime
    Ludus::FoundationParsingJson Ludus::FoundationLogging Ludus::FoundationThreading Ludus::SceneFormat)
ludus_apply_project_defaults(cliff_player)
ludus_compile_renderer_shaders(TARGET cliff_player SHADERS renderer_flat renderer_composite renderer_overlay)
ludus_compile_render_graph(TARGET cliff_player NAME player_raster
    MANIFEST "${sdk_data}/render-graphs/default/main.lushader.json")
if(NOT APPLE)
    install(TARGETS cliff_player RUNTIME DESTINATION bin)
    return()
endif()
set_target_properties(cliff_player PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
install(TARGETS cliff_player RUNTIME DESTINATION Cliff.app/Contents/MacOS)
ludus_install_denoiser_runtime(TARGET cliff_player DESTINATION Cliff.app/Contents/Frameworks)

# Export actual T2 pages including their halo normals. Both page layouts use the same DEM.
set(fixtures ../../../modules/graphics/terrain/tests)
add_executable(cliff_pages pages.cpp ${fixtures}/terrain_test_fixtures.cpp ${fixtures}/lagazuoi_600m.cpp)
target_include_directories(cliff_pages PRIVATE ${fixtures})
target_link_libraries(cliff_pages PRIVATE Ludus::GraphicsTerrain Ludus::FoundationFilesystem Ludus::FoundationParsingJson)
ludus_apply_project_defaults(cliff_pages)
install(TARGETS cliff_pages RUNTIME DESTINATION bin)
