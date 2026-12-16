# Ludus::WorldBudget: the open-world (OW1) budget table, reference workloads, cost estimator
# and reduction search shared by editor preview, cooking and runtime admission.
# Contracts: docs/architecture/world-budgets.md. Depends only on Foundation and the cooked
# terrain and foliage format headers whose byte layouts it models.
add_library(ludus_world_budget STATIC src/world_budget.cpp)
add_library(Ludus::WorldBudget ALIAS ludus_world_budget)
set_target_properties(ludus_world_budget PROPERTIES EXPORT_NAME WorldBudget)
target_sources(ludus_world_budget PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/world_budget/world_budget.h)
target_link_libraries(ludus_world_budget
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::TerrainFormat
    PRIVATE Ludus::FoundationMath Ludus::FoliageFormat)
ludus_apply_project_defaults(ludus_world_budget)

install(TARGETS ludus_world_budget EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_world_budget_tests tests/world_budget_tests.cpp)
    target_link_libraries(ludus_world_budget_tests PRIVATE Ludus::WorldBudget Ludus::FoliageFormat Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_budget_tests)
    ludus_enable_test_exceptions(ludus_world_budget_tests)
    add_test(NAME ludus_world_budget_tests COMMAND ludus_world_budget_tests)
    set_tests_properties(ludus_world_budget_tests PROPERTIES LABELS "unit;content;terrain" TIMEOUT 120)
endif()
