# Installed-SDK foliage player: mounts the World scene the Editor cooked (foliage.luscn), compares its plants with the
# export manifest (foliage.json) and draws them. The Editor test "The SDK foliage scene is the current cook" keeps both
# files current. See docs/architecture/foliage.md#check-a-cooked-scene-against-its-world.
find_package(Ludus CONFIG REQUIRED COMPONENTS Resources GraphicsRenderer FoliagePages FoundationHash FoundationTime)
set(ludus_foliage_scene "${CMAKE_CURRENT_SOURCE_DIR}/foliage.luscn")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/foliage.json")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/foliage.json" ludus_foliage_manifest)
string(JSON ludus_foliage_placements GET "${ludus_foliage_manifest}" foliage 0 placements)
string(JSON ludus_foliage_digest GET "${ludus_foliage_manifest}" foliage 0 placementsSha256)
add_executable(ludus_sdk_cooked_foliage_consumer ../cooked_foliage.cpp)
target_link_libraries(ludus_sdk_cooked_foliage_consumer PRIVATE
    Ludus::Resources Ludus::GraphicsRenderer Ludus::FoliagePages Ludus::FoundationHash Ludus::FoundationTime)
target_compile_definitions(ludus_sdk_cooked_foliage_consumer PRIVATE
    LUDUS_COOKED_FOLIAGE_PLACEMENTS=${ludus_foliage_placements}
    LUDUS_COOKED_FOLIAGE_SHA256="${ludus_foliage_digest}"
    LUDUS_COOKED_FOLIAGE_SCENE="${ludus_foliage_scene}")
target_compile_options(ludus_sdk_cooked_foliage_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_compile_renderer_shaders(TARGET ludus_sdk_cooked_foliage_consumer SHADERS renderer_flat renderer_composite)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_cooked_foliage_consumer PRIVATE
        -fno-exceptions -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
        "SHELL:--embed-file \"${ludus_foliage_scene}@/foliage.luscn\"")
    set_target_properties(ludus_sdk_cooked_foliage_consumer PROPERTIES
        OUTPUT_NAME cooked-foliage SUFFIX ".js"
        LINK_DEPENDS "${ludus_foliage_scene}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    configure_file(../cooked-foliage.html "${CMAKE_BINARY_DIR}/cooked-foliage.html" COPYONLY)
elseif(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME ludus_sdk_cooked_foliage_consumer
        COMMAND ludus_sdk_cooked_foliage_consumer "${CMAKE_CURRENT_BINARY_DIR}/cooked-foliage.ppm")
    set_tests_properties(ludus_sdk_cooked_foliage_consumer PROPERTIES LABELS "foliage;gpu;build-contract" TIMEOUT 120)
endif()
