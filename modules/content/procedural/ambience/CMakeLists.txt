# Ludus::ProceduralAmbience: ambience zones generated from biome weights and terrain water, with author changes kept
# (docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented). Native and web.
add_library(ludus_procedural_ambience STATIC
    src/ambience_distance.cpp
    src/ambience_generation.cpp)
add_library(Ludus::ProceduralAmbience ALIAS ludus_procedural_ambience)
set_target_properties(ludus_procedural_ambience PROPERTIES EXPORT_NAME ProceduralAmbience)
target_sources(ludus_procedural_ambience PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/procedural/ambience/ambience_generation.h)
target_link_libraries(ludus_procedural_ambience
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationMath
        Ludus::Content
        Ludus::ContentAmbience
        Ludus::ProceduralBiome
    PRIVATE
        Ludus::FoundationStrings)
ludus_apply_project_defaults(ludus_procedural_ambience)
# Coverage bytes enter saved Worlds; keep them equal on every host.
target_compile_options(ludus_procedural_ambience PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)

install(TARGETS ludus_procedural_ambience EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_procedural_ambience_tests tests/ambience_generation_tests.cpp)
    target_link_libraries(ludus_procedural_ambience_tests
        PRIVATE Ludus::ProceduralAmbience Ludus::ProceduralEnvironment Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_procedural_ambience_tests)
    ludus_enable_test_exceptions(ludus_procedural_ambience_tests)
    add_test(NAME ludus_procedural_ambience_tests COMMAND ludus_procedural_ambience_tests)
    set_tests_properties(ludus_procedural_ambience_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 60)
endif()
