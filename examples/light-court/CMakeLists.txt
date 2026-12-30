cmake_minimum_required(VERSION 3.29)
project(LightCourt LANGUAGES NONE)
include(CTest)

set(light_court_files
    art/light-court.gltf
    art/light-court.bin
    art/concrete-albedo.png
    art/concrete-normal.png
    art/concrete-surface.png
    art/copper-normal.png
    art/copper-surface.png
    art/enamel-normal.png
    art/enamel-surface.png
    art/graphite-normal.png
    art/graphite-surface.png
    art/step-light.luscene.json
    art/LICENSE.txt
    assets/catalog.json
    authoring/light-court.world.json
    authoring/light-court-blue-hour.world.json
)

# The sample has no program to compile: the target lists its data for the Editor and IDEs.
add_custom_target(light_court SOURCES ${light_court_files})

if(BUILD_TESTING)
    # Fails when a copy of the sample is missing any of its files.
    add_test(NAME sample_files COMMAND "${CMAKE_COMMAND}" -E sha256sum ${light_court_files}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(sample_files PROPERTIES TIMEOUT 20)
endif()
