cmake_minimum_required(VERSION 3.29)
project(LudusTerrainReadbackConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayTerrain GameplayPhysics GraphicsTerrain ContentTerrain TerrainFormat
    ProceduralEnvironment PhysicsCollision FoundationFilesystem FoundationTime)
add_executable(ludus_sdk_terrain_consumer main.cpp)
include("${CMAKE_CURRENT_LIST_DIR}/../terrain.cmake")
ludus_add_sdk_terrain_exercise(ludus_sdk_terrain_consumer)
ludus_apply_app_policy(ludus_sdk_terrain_consumer)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_terrain_consumer PRIVATE -sENVIRONMENT=web -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
    # The existing installed SDK browser artifact picks up pages in the raster output directory.
    set_target_properties(ludus_sdk_terrain_consumer PROPERTIES
        OUTPUT_NAME terrain_readback SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    configure_file(terrain_readback.html "${CMAKE_BINARY_DIR}/terrain_readback.html" COPYONLY)
endif()
