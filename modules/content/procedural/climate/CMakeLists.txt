# Ludus::ProceduralClimate: EG5 climate profiles and generated weather presets, seasonal schedules and feathered
# regions (docs/architecture/environment-generation.md#seasonal-climates-eg5-implemented). It writes authored climate
# sources for Ludus::ContentWeather and never links the weather runtime. Native and web.
add_library(ludus_procedural_climate STATIC
    src/climate_profile.cpp
    src/climate_zones.cpp
    src/climate_generation.cpp)
add_library(Ludus::ProceduralClimate ALIAS ludus_procedural_climate)
set_target_properties(ludus_procedural_climate PROPERTIES EXPORT_NAME ProceduralClimate)
target_sources(ludus_procedural_climate PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/procedural/climate/climate_generation.h
        include/ludus/content/procedural/climate/climate_profile.h)
target_link_libraries(ludus_procedural_climate
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationStrings
        Ludus::Content
        Ludus::ContentWeather
        Ludus::ProceduralEnvironment
        Ludus::WeatherFormat
    PRIVATE
        Ludus::FoundationMath
        Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_procedural_climate)
# Keep region choice and rounded values equal on every host.
target_compile_options(ludus_procedural_climate PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)

install(TARGETS ludus_procedural_climate EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

# Starting profiles for games that generate climates with the installed SDK; the Editor embeds the same files.
install(DIRECTORY profiles/ DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/climate-profiles"
    FILES_MATCHING PATTERN "*.climateprofile.json")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_procedural_climate_tests
        tests/climate_generation_tests.cpp
        tests/climate_profile_tests.cpp)
    # The generation tests replay the cooked climate and read it back as EG0 normals, EG2 weights and scatter keys.
    target_link_libraries(ludus_procedural_climate_tests
        PRIVATE
            Ludus::ProceduralClimate
            Ludus::ProceduralBiome
            Ludus::GameplayWeather
            Ludus::FoundationMath
            Catch2::Catch2WithMain)
    # The shipped profiles are read from the source tree on native hosts.
    if(NOT EMSCRIPTEN AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        target_sources(ludus_procedural_climate_tests PRIVATE tests/climate_shipped_profile_tests.cpp)
        target_compile_definitions(ludus_procedural_climate_tests PRIVATE
            LUDUS_CLIMATE_PROFILES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/profiles")
        target_link_libraries(ludus_procedural_climate_tests PRIVATE ludus_test_files)
    endif()
    ludus_apply_project_defaults(ludus_procedural_climate_tests)
    ludus_enable_test_exceptions(ludus_procedural_climate_tests)
    add_test(NAME ludus_procedural_climate_tests COMMAND ludus_procedural_climate_tests)
    set_tests_properties(ludus_procedural_climate_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120)
endif()
