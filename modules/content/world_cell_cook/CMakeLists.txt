# Ludus::WorldCellCook: automatic partition of a saved World into spatial cells
# (world partition, OW2). It groups objects that must activate together, gives
# each one owner cell, collects every cell's activation set and content
# dependencies, and writes a LUWCM manifest through Ludus::WorldCells. The
# partition strategy is an interface. Foundation and content only, so it builds
# for native and browser targets. In-tree only until an SDK consumer needs it.
add_library(ludus_world_cell_cook STATIC
    src/world_cell_partition.cpp
    src/world_cell_resolution.cpp
    src/world_cell_grouping.cpp
    src/world_cell_assembly.cpp
    src/world_cell_cook.cpp
)
add_library(Ludus::WorldCellCook ALIAS ludus_world_cell_cook)
target_sources(ludus_world_cell_cook PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/world_cell_cook/world_cell_cook.h
        include/ludus/content/world_cell_cook/world_cell_partition.h)
target_link_libraries(ludus_world_cell_cook
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationMath Ludus::Content
        Ludus::WorldCellFormat Ludus::WorldCells)
ludus_apply_project_defaults(ludus_world_cell_cook)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_world_cell_cook_tests
        tests/world_cell_test_world.cpp
        tests/static_cluster_tests.cpp
        tests/world_cell_partition_tests.cpp
        tests/world_cell_cook_tests.cpp
        tests/world_cell_repair_tests.cpp
    )
    target_link_libraries(ludus_world_cell_cook_tests PRIVATE Ludus::WorldCellCook Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_cell_cook_tests)
    ludus_enable_test_exceptions(ludus_world_cell_cook_tests)
    add_test(NAME ludus_world_cell_cook_tests COMMAND ludus_world_cell_cook_tests)
    set_tests_properties(ludus_world_cell_cook_tests PROPERTIES LABELS "unit;content;world" TIMEOUT 120)
endif()
