# Ludus::ProceduralBiome: EG1 data-only biome definitions, project palettes,
# validation with repairs, canonical JSON sources and order-independent digests
# (docs/architecture/environment-generation.md#biome-definitions-eg1-implemented).
# Holds no placement; the foliage cooker keeps it. Native and web.
add_library(ludus_procedural_biome STATIC
    src/biome_definition.cpp
    src/biome_validation.cpp
    src/biome_source.cpp
    src/biome_catalog.cpp)
add_library(Ludus::ProceduralBiome ALIAS ludus_procedural_biome)
set_target_properties(ludus_procedural_biome PROPERTIES EXPORT_NAME ProceduralBiome)
target_sources(ludus_procedural_biome PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/procedural/biome/biome_definition.h
        include/ludus/content/procedural/biome/biome_source.h)
target_link_libraries(ludus_procedural_biome
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationStrings
        Ludus::Content
        Ludus::ProceduralCore
        Ludus::ProceduralEnvironment
    PRIVATE
        Ludus::FoundationMath
        Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_procedural_biome)

install(TARGETS ludus_procedural_biome EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_procedural_biome_tests tests/biome_definition_tests.cpp)
    target_link_libraries(ludus_procedural_biome_tests PRIVATE Ludus::ProceduralBiome Catch2::Catch2WithMain)
    # The source tests read fixture files from the source tree on native hosts.
    if(NOT EMSCRIPTEN AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        target_sources(ludus_procedural_biome_tests PRIVATE tests/biome_source_tests.cpp)
        target_compile_definitions(ludus_procedural_biome_tests PRIVATE
            LUDUS_BIOME_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
        target_link_libraries(ludus_procedural_biome_tests PRIVATE ludus_test_files)
    endif()
    ludus_apply_project_defaults(ludus_procedural_biome_tests)
    ludus_enable_test_exceptions(ludus_procedural_biome_tests)
    add_test(NAME ludus_procedural_biome_tests COMMAND ludus_procedural_biome_tests)
    set_tests_properties(ludus_procedural_biome_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120)
endif()
