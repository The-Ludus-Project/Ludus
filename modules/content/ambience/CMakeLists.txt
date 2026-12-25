# Ludus::ContentAmbience: the spatial ambience zones of a World, their checks and JSON form
# (docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented). The Editor, the prepared playable World
# and Ludus::GameplayAmbience share it. Native and web.
add_library(ludus_content_ambience STATIC
    src/ambience_json.cpp
    src/ambience_text.cpp
    src/ambience_validation.cpp
    src/ambience_zones.cpp)
add_library(Ludus::ContentAmbience ALIAS ludus_content_ambience)
set_target_properties(ludus_content_ambience PROPERTIES EXPORT_NAME ContentAmbience)
target_sources(ludus_content_ambience PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/ambience/ambience_zones.h)
target_link_libraries(ludus_content_ambience
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationMath
        Ludus::FoundationParsingJson
        Ludus::FoundationStrings
        Ludus::Content
        Ludus::SceneFormat
        Ludus::WeatherFormat)
ludus_apply_project_defaults(ludus_content_ambience)
# Coverage and response values enter the deterministic mix; keep them equal on every host.
target_compile_options(ludus_content_ambience PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)

install(TARGETS ludus_content_ambience EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_content_ambience_tests tests/ambience_zones_tests.cpp)
    target_link_libraries(ludus_content_ambience_tests PRIVATE Ludus::ContentAmbience Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_content_ambience_tests)
    ludus_enable_test_exceptions(ludus_content_ambience_tests)
    add_test(NAME ludus_content_ambience_tests COMMAND ludus_content_ambience_tests)
    set_tests_properties(ludus_content_ambience_tests PROPERTIES LABELS "unit;content" TIMEOUT 60)
endif()
