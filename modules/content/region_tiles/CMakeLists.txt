# Ludus::RegionTiles: validating runtime reader of cooked regional plan tiles (Ludus::PlanFormat).
# It links no planner, cache or terrain code, so a game can load published tiles without the generator.
add_library(ludus_region_tiles STATIC src/region_tile.cpp)
add_library(Ludus::RegionTiles ALIAS ludus_region_tiles)
set_target_properties(ludus_region_tiles PROPERTIES EXPORT_NAME RegionTiles)
target_sources(ludus_region_tiles PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/region_tiles/region_tile.h)
target_link_libraries(ludus_region_tiles
    PUBLIC Ludus::PlanFormat Ludus::FoundationBase Ludus::FoundationContainers
    PRIVATE Ludus::Content)
ludus_apply_project_defaults(ludus_region_tiles)
install(TARGETS ludus_region_tiles EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_region_tiles_tests tests/region_tile_tests.cpp)
    target_link_libraries(ludus_region_tiles_tests PRIVATE Ludus::RegionTiles Ludus::Content Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_region_tiles_tests)
    ludus_enable_test_exceptions(ludus_region_tiles_tests)
    add_test(NAME ludus_region_tiles_tests COMMAND ludus_region_tiles_tests)
    set_tests_properties(ludus_region_tiles_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 30)
endif()
