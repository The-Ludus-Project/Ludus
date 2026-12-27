# Ludus::WorldCells encodes LUWCM World cell manifests for cookers, validates
# and reads them at runtime without allocating, and compares two manifests by
# cell identity (world partition, OW2).
add_library(ludus_world_cells STATIC
    src/world_cell_reading.cpp
    src/world_cell_validation.cpp
    src/world_cell_encoding.cpp
    src/world_cell_comparison.cpp
    src/static_clusters.cpp
)
add_library(Ludus::WorldCells ALIAS ludus_world_cells)
set_target_properties(ludus_world_cells PROPERTIES EXPORT_NAME WorldCells)
target_sources(ludus_world_cells PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/world_cells/world_cells.h
        include/ludus/content/world_cells/static_clusters.h)
target_link_libraries(ludus_world_cells
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationMath Ludus::Content
        Ludus::WorldCellFormat)
ludus_apply_project_defaults(ludus_world_cells)

install(TARGETS ludus_world_cells EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_world_cells_tests tests/world_cells_tests.cpp)
    target_link_libraries(ludus_world_cells_tests PRIVATE Ludus::WorldCells Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_cells_tests)
    ludus_enable_test_exceptions(ludus_world_cells_tests)
    add_test(NAME ludus_world_cells_tests COMMAND ludus_world_cells_tests)
    set_tests_properties(ludus_world_cells_tests PROPERTIES LABELS "unit;content;world" TIMEOUT 60)
endif()
