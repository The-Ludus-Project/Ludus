cmake_minimum_required(VERSION 3.29)
project(VoxelWorld LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayPlayableWorld GraphicsRenderer Platform)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release"
        OR NOT Ludus_BUILD_FLAVOR STREQUAL "Release")
    message(FATAL_ERROR "Use a Linux Release SDK and a Release build for the voxel World package.")
endif()

# Compile the Play application sources again, using only installed engine targets and recipes. The driver is the cliff
# trial's: it draws one Editor-prepared snapshot and measures it.
function(ludus_apply_project_defaults target)
    ludus_apply_app_policy(${target})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endfunction()
get_filename_component(sdk_data "${Ludus_SDK_MANIFEST}" DIRECTORY)
set(player ../../../apps/first_person_player)
add_executable(voxel_player ../cliff_world/main.cpp ${player}/player_scene.cpp
    ${player}/../cooked_scene/cooked_scene.cpp ${player}/player_renderer.cpp ${player}/raster_trial.cpp)
target_include_directories(voxel_player PRIVATE ${player})
target_link_libraries(voxel_player PRIVATE Ludus::GameplayTraversal Ludus::GameplayPlayableWorld
    Ludus::GraphicsRenderer Ludus::Platform Ludus::FoundationFilesystem Ludus::FoundationTime
    Ludus::FoundationParsingJson Ludus::FoundationLogging Ludus::FoundationThreading Ludus::SceneFormat)
ludus_apply_project_defaults(voxel_player)
# Assertions name source files; keep the build machine's folders out of the package.
get_filename_component(repository "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
target_compile_options(voxel_player PRIVATE "-ffile-prefix-map=${repository}/=")
ludus_compile_renderer_shaders(TARGET voxel_player SHADERS renderer_flat renderer_composite renderer_overlay)
ludus_compile_render_graph(TARGET voxel_player NAME player_raster
    MANIFEST "${sdk_data}/render-graphs/default/main.lushader.json")

# The package is this executable beside the World's Play snapshot.
set(LUDUS_VOXEL_WORLD "" CACHE FILEPATH "world.luplay that the Editor prepared")
if(NOT EXISTS "${LUDUS_VOXEL_WORLD}")
    message(FATAL_ERROR "Set LUDUS_VOXEL_WORLD to the world.luplay that the Editor prepared.")
endif()
install(TARGETS voxel_player RUNTIME DESTINATION bin)
install(FILES "${LUDUS_VOXEL_WORLD}" DESTINATION share/voxel-world RENAME world.luplay)
