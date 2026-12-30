# Installed-SDK T2 static terrain adapter (Ludus::GraphicsTerrain): the native GPU suite's Lagazuoi and palette
# scenes, drawn through the installed renderer_terrain_static recipe and compared with the same CPU oracles. The
# scene and fixture sources are the module's test sources, compiled here against the installed SDK. In a browser
# build the page lands beside the raster consumers, so the raster browser suite runs it (browser-suites.json).
find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayTerrain GraphicsTerrain ContentTerrain GraphicsRhi FoundationMath FoundationTime)
set(ludus_terrain_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/graphics/terrain/tests")
add_executable(ludus_sdk_terrain_static_consumer
    ../terrain_static.cpp
    "${ludus_terrain_tests}/terrain_static_scenes.cpp"
    "${ludus_terrain_tests}/terrain_motion_precision.cpp"
    "${ludus_terrain_tests}/terrain_test_fixtures.cpp"
    "${ludus_terrain_tests}/lagazuoi_600m.cpp"
)
target_include_directories(ludus_sdk_terrain_static_consumer PRIVATE "${ludus_terrain_tests}")
target_link_libraries(ludus_sdk_terrain_static_consumer PRIVATE Ludus::GameplayTerrain Ludus::GraphicsTerrain Ludus::FoundationTime)
target_compile_options(ludus_sdk_terrain_static_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_terrain_static_consumer SHADERS renderer_terrain_static)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_terrain_static_consumer PRIVATE
        -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_terrain_static_consumer PROPERTIES
        OUTPUT_NAME terrain_static SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    configure_file(../terrain_static.html "${CMAKE_BINARY_DIR}/terrain_static.html" COPYONLY)
else()
    find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayPlayableWorld GraphicsRenderer FoundationThreading)
    target_sources(ludus_sdk_terrain_static_consumer PRIVATE ../foliage_player.cpp)
    target_link_libraries(ludus_sdk_terrain_static_consumer PRIVATE Ludus::GameplayPlayableWorld Ludus::GraphicsRenderer Ludus::FoundationThreading)
    ludus_compile_renderer_shaders(TARGET ludus_sdk_terrain_static_consumer SHADERS renderer_flat)
    add_test(NAME ludus_sdk_terrain_static_consumer COMMAND ludus_sdk_terrain_static_consumer)
    set_tests_properties(ludus_sdk_terrain_static_consumer PROPERTIES LABELS "terrain;gpu;build-contract" TIMEOUT 300)
endif()
