cmake_minimum_required(VERSION 3.29)
project(WhiteFurnace LANGUAGES NONE)

add_custom_target(white_furnace SOURCES
    art/LICENSE.txt
    art/white-furnace.pbrt
    assets/catalog.json
    authoring/white-furnace.world.json
)

enable_testing()
add_test(NAME white_furnace_assets COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckAssets.cmake")
