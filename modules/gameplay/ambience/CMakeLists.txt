# Ludus::GameplayAmbience: the deterministic listener mix of a World's ambience zones and its route trace
# (docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented). It decides which cues play and never
# links audio playback, so Play, exported apps, the Editor and tests share one result. Native and web.
add_library(ludus_gameplay_ambience STATIC
    src/ambience_mixer.cpp
    src/ambience_route.cpp)
add_library(Ludus::GameplayAmbience ALIAS ludus_gameplay_ambience)
set_target_properties(ludus_gameplay_ambience PROPERTIES EXPORT_NAME GameplayAmbience)
target_sources(ludus_gameplay_ambience PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/gameplay/ambience/ambience_mixer.h
        include/ludus/gameplay/ambience/ambience_route.h)
target_link_libraries(ludus_gameplay_ambience
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationMath
        Ludus::Content
        Ludus::ContentAmbience
        Ludus::SceneFormat)
ludus_apply_project_defaults(ludus_gameplay_ambience)
# Shares and gains are compared between hosts and between Play and an exported app.
target_compile_options(ludus_gameplay_ambience PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)

install(TARGETS ludus_gameplay_ambience EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_gameplay_ambience_tests
        tests/ambience_mixer_tests.cpp
        tests/ambience_route_tests.cpp)
    target_link_libraries(ludus_gameplay_ambience_tests PRIVATE Ludus::GameplayAmbience Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_ambience_tests)
    ludus_enable_test_exceptions(ludus_gameplay_ambience_tests)
    add_test(NAME ludus_gameplay_ambience_tests COMMAND ludus_gameplay_ambience_tests)
    set_tests_properties(ludus_gameplay_ambience_tests PROPERTIES LABELS "unit;gameplay" TIMEOUT 60)
endif()
