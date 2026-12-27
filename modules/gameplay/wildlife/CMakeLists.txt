add_library(ludus_gameplay_wildlife STATIC src/population.cpp)
add_library(Ludus::GameplayWildlife ALIAS ludus_gameplay_wildlife)
set_target_properties(ludus_gameplay_wildlife PROPERTIES EXPORT_NAME GameplayWildlife)
target_sources(ludus_gameplay_wildlife PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/gameplay/wildlife/population.h)
target_link_libraries(ludus_gameplay_wildlife
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::ProceduralBiome Ludus::ProceduralClimate
    PRIVATE Ludus::GameplayWorld Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_gameplay_wildlife)
target_compile_options(ludus_gameplay_wildlife PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)
install(TARGETS ludus_gameplay_wildlife EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_gameplay_wildlife_tests tests/population_tests.cpp)
    target_include_directories(ludus_gameplay_wildlife_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_link_libraries(ludus_gameplay_wildlife_tests PRIVATE Ludus::GameplayWildlife Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_wildlife_tests)
    ludus_enable_test_exceptions(ludus_gameplay_wildlife_tests)
    add_test(NAME ludus_gameplay_wildlife_tests COMMAND ludus_gameplay_wildlife_tests)
    set_tests_properties(ludus_gameplay_wildlife_tests PROPERTIES LABELS "unit;gameplay" TIMEOUT 30)
endif()
