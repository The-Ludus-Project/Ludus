# Ludus::EnvironmentPack: LA4 versioned environment packs with portable asset bindings
# (docs/architecture/open-world.md#environment-packs-la4-implemented). Reads pack libraries, resolves a project's packs
# offline and installs their reachable content in one transaction. File access follows Ludus::Content: it reports
# Unsupported where that library has none, so the web build compiles the sources only.
add_library(ludus_environment_pack STATIC
    src/environment_credits.cpp
    src/environment_install.cpp
    src/environment_lock.cpp
    src/environment_manifest.cpp
    src/environment_resolution.cpp
    src/installed_kit.cpp
    src/kit_assembly_source.cpp
    src/kit_merge.cpp
    src/kit_placement.cpp
    src/kit_source.cpp
    src/kit_world.cpp
    src/pack_audio.cpp
    src/pack_contents.cpp
    src/pack_findings.cpp
    src/pack_json.cpp
    src/pack_library.cpp
    src/pack_selection.cpp
    src/source_elements.cpp)
add_library(Ludus::EnvironmentPack ALIAS ludus_environment_pack)
set_target_properties(ludus_environment_pack PROPERTIES EXPORT_NAME EnvironmentPack)
target_sources(ludus_environment_pack PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/environment_pack/construction_kit.h
        include/ludus/content/environment_pack/environment_install.h
        include/ludus/content/environment_pack/environment_pack.h)
target_link_libraries(ludus_environment_pack
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationMath
        Ludus::FoundationStrings
        Ludus::Content
        Ludus::ProceduralBiome
        Ludus::SceneCook
    PRIVATE
        Ludus::AudioContent
        Ludus::FoundationIdentity
        Ludus::FoundationParsingJson
        Ludus::GameplayWeather
        Ludus::WeatherFormat)
ludus_apply_project_defaults(ludus_environment_pack)

install(TARGETS ludus_environment_pack EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

# Minimal Ludus-authored packs; tests and the SDK resolve the same installed tree.
install(DIRECTORY packs/ DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/environment_packs")

# File access and fixture stores need a native host.
if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_environment_pack_tests
        tests/construction_kit_tests.cpp
        tests/environment_install_tests.cpp
        tests/environment_manifest_tests.cpp
        tests/environment_workspace.cpp
        tests/village_kit_tests.cpp)
    target_compile_definitions(ludus_environment_pack_tests PRIVATE
        LUDUS_ENVIRONMENT_PACKS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/packs"
        LUDUS_ENVIRONMENT_AUTHORING_DIR="${CMAKE_CURRENT_SOURCE_DIR}/authoring")
    # Climate bindings cook a LUWTH fixture with the climate cooker.
    target_link_libraries(ludus_environment_pack_tests PRIVATE
        Ludus::EnvironmentPack
        Ludus::AudioContent
        Ludus::ContentWeather
        Ludus::GameplayTraversal
        ludus_test_files
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_environment_pack_tests)
    ludus_enable_test_exceptions(ludus_environment_pack_tests)
    add_test(NAME ludus_environment_pack_tests COMMAND ludus_environment_pack_tests)
    set_tests_properties(ludus_environment_pack_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120)

    # The village kit's descriptions follow from its authoring script; its meshes are cooked separately with --cook.
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_custom_target(ludus_generate_village_kit
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/authoring/village_kit.py"
        COMMENT "Generating the village construction kit"
        VERBATIM)
    add_test(NAME ludus_village_kit_current
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/authoring/village_kit.py" --check)
    set_tests_properties(ludus_village_kit_current PROPERTIES LABELS "unit;content;generated-source" TIMEOUT 60)
endif()
